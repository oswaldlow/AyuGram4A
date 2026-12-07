#include "tg3ds/app/controller.hpp"

#include <algorithm>
#include <cerrno>
#include <limits>
#include <set>
#include <tuple>
#include <sys/stat.h>

namespace tg3ds::app {
namespace {
using MessageKey = std::tuple<int, std::int64_t, std::int32_t>;
MessageKey key(const mtproto::ApiMessage& message, mtproto::ApiPeerRef fallback = {}) {
    const auto peer = message.peer.type == mtproto::ApiPeerType::None ? fallback : message.peer;
    return {static_cast<int>(peer.type), peer.id, message.id};
}
}

bool AppController::message_expired(const mtproto::ApiMessage& message) const {
    if (message.id <= 0 || message.ttl_period == 0) return false;
    const auto now = platform::unix_time_microseconds() / 1000000LL +
                     runtime_state_.time_offset_seconds;
    // An invalid declared timer cannot be treated as an ordinary permanent
    // message. int64 arithmetic also handles the int32 date rollover safely.
    return message.ttl_period < 0 || message.timestamp <= 0 ||
        static_cast<std::int64_t>(message.timestamp) + message.ttl_period <= now;
}

void AppController::queue_private_media(const mtproto::ApiMedia& media) {
    const auto path = private_media_path(media);
    const auto outgoing_source = [&](const PendingSend& pending) {
        return pending.active && (pending.local_path == path || pending.source_path == path);
    };
    if (outgoing_source(pending_send_) ||
        std::any_of(queued_sends_.begin(), queued_sends_.end(), outgoing_source)) return;
    struct stat info{};
    if (path.empty()) return;
    const bool absent = ::stat(path.c_str(), &info) != 0 && errno == ENOENT;
    const bool part_absent = ::stat((path + ".part").c_str(), &info) != 0 && errno == ENOENT;
    if (absent && part_absent && (!pending_media_.active || pending_media_.path != path)) return;
    if (!path.empty() && std::find(privacy_media_cleanup_paths_.begin(),
            privacy_media_cleanup_paths_.end(), path) == privacy_media_cleanup_paths_.end())
        privacy_media_cleanup_paths_.push_back(path);
}

void AppController::remember_expired_message(const mtproto::ApiMessage& message) {
    mtproto::ApiMessage tombstone;
    tombstone.id = message.id;
    tombstone.peer = message.peer;
    tombstone.topic_id = message.topic_id;
    privacy_expired_messages_.push_back(tombstone);
    queue_private_media(message.media_info);
}

bool AppController::purge_message_privacy(bool force, bool legacy) {
    if (privacy_purge_active_ || session_.user_id <= 0) return false;
    const auto tick = platform::monotonic_time_microseconds();
    if (!force && tick < next_privacy_check_us_) return false;
    next_privacy_check_us_ = tick + 1000000;
    privacy_purge_active_ = true;
    struct Reset { bool& flag; ~Reset() { flag = false; } } reset{privacy_purge_active_};

    std::set<MessageKey> expired, blocked, live;
    std::vector<mtproto::ApiMessage> retained_timers;
    for (const auto& message : privacy_expired_messages_) {
        if (legacy || message.ttl_period == 0) {
            expired.insert(key(message));
            queue_private_media(message.media_info);
        } else {
            const auto path = private_media_path(message.media_info);
            struct stat info{};
            if (::stat(path.c_str(), &info) == 0 || ::stat((path + ".part").c_str(), &info) == 0 ||
                (pending_media_.active && pending_media_.path == path) || message_expired(message))
                retained_timers.push_back(message);
        }
    }
    const auto server_now = platform::unix_time_microseconds() / 1000000LL + runtime_state_.time_offset_seconds;
    if (pending_media_.active && pending_media_.message_id > 0 &&
        pending_media_.expires_at > server_now && pending_media_.media.ttl_seconds == 0) {
        const auto peer = peer_ref_for(pending_media_.peer);
        mtproto::ApiMessage timer;
        timer.id = pending_media_.message_id; timer.peer = peer;
        timer.timestamp = static_cast<std::int32_t>(std::min<std::int64_t>(
            pending_media_.expires_at - 1, std::numeric_limits<std::int32_t>::max()));
        const auto remaining = pending_media_.expires_at - timer.timestamp;
        if (remaining > 0 && remaining <= std::numeric_limits<std::int32_t>::max()) {
            timer.ttl_period = static_cast<std::int32_t>(remaining);
            timer.media_info.kind = pending_media_.media.kind;
            timer.media_info.id = pending_media_.media.id;
            timer.media_info.mime_type = pending_media_.media.mime_type;
            const auto path = private_media_path(timer.media_info);
            const auto known = std::find_if(retained_timers.begin(), retained_timers.end(), [&](const auto& candidate) {
                return key(candidate) == key(timer) && private_media_path(candidate.media_info) == path;
            });
            if (known != retained_timers.end()) *known = std::move(timer);
            else if (retained_timers.size() < 512) retained_timers.push_back(std::move(timer));
            else queue_private_media(pending_media_.media);
        }
    }
    if (pending_media_.active && pending_media_.message_id > 0 &&
        ((pending_media_.expires_at != 0 && pending_media_.expires_at <= server_now) ||
         pending_media_.media.ttl_seconds != 0)) {
        mtproto::ApiMessage tombstone;
        tombstone.id = pending_media_.message_id;
        tombstone.peer = peer_ref_for(pending_media_.peer);
        expired.insert(key(tombstone));
        queue_private_media(pending_media_.media);
        if (!pending_media_.path.empty()) privacy_media_cleanup_paths_.push_back(pending_media_.path);
    }
    const auto canonical_peer = [this](std::size_t i) {
        return i == 0 ? mtproto::ApiPeerRef{mtproto::ApiPeerType::User, session_.user_id}
            : (i <= contacts_.size() ? peer_ref_for(contacts_[i - 1].peer) : mtproto::ApiPeerRef{});
    };
    const auto scan = [&](const mtproto::ApiMessage& message, mtproto::ApiPeerRef peer) {
        if (message.id <= 0) return;
        if (legacy || message_expired(message)) expired.insert(key(message, peer));
        else live.insert(key(message, peer));
        if (message.media_info.ttl_seconds != 0) blocked.insert(key(message, peer));
        if (legacy || message.ttl_period <= 0 || message_expired(message) ||
            message.media_info.ttl_seconds != 0 || message.media_info.id == 0) return;
        const auto path = private_media_path(message.media_info);
        auto timer = std::find_if(retained_timers.begin(), retained_timers.end(), [&](const auto& candidate) {
            return key(candidate) == key(message, peer) && private_media_path(candidate.media_info) == path;
        });
        if (timer != retained_timers.end()) {
            timer->timestamp = message.timestamp; timer->ttl_period = message.ttl_period;
            return;
        }
        struct stat info{};
        if (::stat(path.c_str(), &info) != 0 && ::stat((path + ".part").c_str(), &info) != 0 &&
            (!pending_media_.active || pending_media_.path != path)) return;
        // Bound the registry on a small handheld. If unusually many timed
        // attachments are cached, discard surplus cache files immediately.
        if (retained_timers.size() >= 512) { queue_private_media(message.media_info); return; }
        mtproto::ApiMessage metadata;
        metadata.id = message.id;
        metadata.peer = message.peer.type == mtproto::ApiPeerType::None ? peer : message.peer;
        metadata.timestamp = message.timestamp; metadata.ttl_period = message.ttl_period;
        metadata.media_info.kind = message.media_info.kind;
        metadata.media_info.id = message.media_info.id;
        metadata.media_info.mime_type = message.media_info.mime_type;
        retained_timers.push_back(std::move(metadata));
    };
    const auto each_message = [&](const auto& visit) {
        for (std::size_t i = 0; i < histories_.size(); ++i)
            for (auto& message : histories_[i]) visit(message, canonical_peer(i));
        for (std::size_t i = 0; i < dialog_previews_.size(); ++i)
            visit(dialog_previews_[i], canonical_peer(i));
        for (auto& message : pending_history_) visit(message, peer_ref_for(loading_peer_));
        for (auto& message : pending_topic_history_) visit(message, peer_ref_for(topic_history_loading_peer_));
        for (auto& history : forum_topic_histories_)
            for (auto& message : history.messages) visit(message, peer_ref_for(history.peer));
        for (auto& topics : forum_topics_)
            for (auto& topic : topics.topics) visit(topic.preview, peer_ref_for(topics.peer));
        for (auto& change : history_live_changes_.mutations) if (!change.deleted)
            visit(change.message, peer_ref_for(loading_peer_));
        for (auto& change : topic_history_live_changes_.mutations) if (!change.deleted)
            visit(change.message, peer_ref_for(topic_history_loading_peer_));
        for (auto& change : message_tool_.changes.mutations) if (!change.deleted)
            visit(change.message, peer_ref_for(message_tool_.peer));
    };
    each_message(scan);
    for (const auto& timer : retained_timers) if (message_expired(timer)) {
        queue_private_media(timer.media_info);
        if (!live.count(key(timer))) expired.insert(key(timer));
    }
    retained_timers.erase(std::remove_if(retained_timers.begin(), retained_timers.end(),
        [this](const auto& timer) { return message_expired(timer); }), retained_timers.end());
    privacy_expired_messages_ = std::move(retained_timers);
    bool changed = legacy || !expired.empty();
    each_message([&](mtproto::ApiMessage& message, mtproto::ApiPeerRef peer) {
        if (expired.count(key(message, peer)) || blocked.count(key(message, peer)))
            queue_private_media(message.media_info);
        if (!blocked.count(key(message, peer))) return;
        auto& media = message.media_info;
        if (media.access_hash || !media.file_reference.empty() || !media.thumbnail.empty() ||
            !media.waveform.empty() || !message.no_forwards) changed = true;
        const auto kind = media.kind;
        const auto id = media.id;
        const auto ttl = media.ttl_seconds == 0 ? 1 : media.ttl_seconds;
        media = {};
        media.kind = kind; media.id = id; media.ttl_seconds = ttl;
        message.no_forwards = true;
    });
    const auto model_expired = [&](const Message& message) {
        mtproto::ApiMessage raw;
        raw.id = message.id; raw.timestamp = message.timestamp; raw.ttl_period = message.ttl_period;
        if (model_.selected_dialog < model_.dialogs.size())
            raw.peer = peer_ref_for(peer_for_dialog(model_.selected_dialog));
        return legacy || message_expired(raw) || expired.count(key(raw)) != 0 ||
            blocked.count(key(raw)) != 0;
    };
    const auto search_end = std::remove_if(model_.message_search_results.begin(),
        model_.message_search_results.end(), model_expired);
    if (search_end != model_.message_search_results.end()) {
        model_.message_search_results.erase(search_end, model_.message_search_results.end());
        changed = true;
    }
    // Timed-media placeholders keep their id for late edits, but absent files
    // must not cause a rewrite every frame. Only an existing copy needs work.
    if (!changed && !privacy_cache_retry_ && !privacy_scan_all_media_ &&
        privacy_media_cleanup_paths_.empty()) return false;

    // Finish old immutable snapshots and file append jobs BEFORE unlinking.
    // A late job must never recreate content after this privacy transaction.
    cancel_cache_continuations();
    drain_cache_writer();
    stop_media_key_thread();
    reset_media_transport(true);
    media_resume_result_ = {};
    requested_media_ = {};
    media_failures_.clear();

    const auto removed = [&](const mtproto::ApiMessage& message, mtproto::ApiPeerRef peer) {
        return legacy || (message.id > 0 && expired.count(key(message, peer)) != 0);
    };
    const auto prune = [&](auto& messages, mtproto::ApiPeerRef peer) {
        messages.erase(std::remove_if(messages.begin(), messages.end(),
            [&](const auto& message) { return removed(message, peer); }), messages.end());
    };
    for (std::size_t i = 0; i < histories_.size(); ++i) {
        const auto before = histories_[i].size();
        prune(histories_[i], canonical_peer(i));
        if (legacy) { history_loaded_[i] = false; history_complete_[i] = false; }
        if (histories_[i].size() != before) history_complete_[i] = false;
    }
    for (std::size_t i = 0; i < dialog_previews_.size(); ++i)
        if (removed(dialog_previews_[i], canonical_peer(i))) {
            dialog_previews_[i] = histories_[i].empty() ? mtproto::ApiMessage{} : histories_[i].back();
        }
    prune(pending_history_, peer_ref_for(loading_peer_));
    prune(pending_topic_history_, peer_ref_for(topic_history_loading_peer_));
    for (auto& history : forum_topic_histories_) {
        const auto before = history.messages.size();
        prune(history.messages, peer_ref_for(history.peer));
        if (legacy) history.loaded = false;
        if (legacy || before != history.messages.size()) history.complete = false;
    }
    for (auto& topics : forum_topics_)
        for (auto& topic : topics.topics)
            if (removed(topic.preview, peer_ref_for(topics.peer))) topic.preview = {};
    const auto redact_journal = [&](HistoryChanges& journal, mtproto::ApiPeerRef peer) {
        for (auto& change : journal.mutations) if (removed(change.message, peer)) {
            mtproto::ApiMessage tombstone;
            tombstone.id = change.message.id;
            tombstone.peer = change.message.peer;
            tombstone.topic_id = change.message.topic_id;
            change.message = std::move(tombstone);
            change.deleted = true;
            change.edited = false;
        }
        journal.bytes = 0;
        for (const auto& change : journal.mutations)
            journal.bytes += cache::message_memory_bytes(change.message);
    };
    redact_journal(history_live_changes_, peer_ref_for(loading_peer_));
    redact_journal(topic_history_live_changes_, peer_ref_for(topic_history_loading_peer_));
    redact_journal(message_tool_.changes, peer_ref_for(message_tool_.peer));
    for (const auto& entry : expired) {
        mtproto::ApiMessage tombstone;
        tombstone.peer = {static_cast<mtproto::ApiPeerType>(std::get<0>(entry)), std::get<1>(entry)};
        tombstone.id = std::get<2>(entry);
        record_history_change(tombstone, true);
        if (dialogs_loading_) dialogs_live_deletions_.push_back({tombstone.peer, tombstone.id});
    }
    privacy_expired_messages_.erase(std::remove_if(privacy_expired_messages_.begin(),
        privacy_expired_messages_.end(), [&](const auto& message) {
            return legacy || message_expired(message) || expired.count(key(message)) != 0;
        }), privacy_expired_messages_.end());
    if (legacy) { invalidate_history_load(); reset_message_tools(); }
    if (changed) { model_.incoming_notices.clear(); ++model_.message_layout_revision; ++media_work_revision_; }

    privacy_scan_all_media_ = privacy_scan_all_media_ || legacy;
    const bool media_clean = clean_private_media(privacy_scan_all_media_);
    if (media_clean) privacy_scan_all_media_ = false;
    // Never restore expired bodies on storage failure. Retry deletion/save
    // while keeping the visible model sanitized.
    if (changed || privacy_cache_retry_) privacy_cache_retry_ = !checkpoint_private_cache();
    if (!media_clean || privacy_cache_retry_)
        model_.detail = "Private cache cleanup will retry. Check the SD card";
    // Expiry can be discovered by a save between periodic pump checks. Keep
    // every visible projection (including reply/dialog/topic previews) in
    // sync immediately; the guard prevents recursive expiry during rebuild.
    if (changed) rebuild_model();
    return changed;
}
}
