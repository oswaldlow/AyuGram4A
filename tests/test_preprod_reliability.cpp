#include <cassert>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "tg3ds/app/controller.hpp"
#include "tg3ds/ui/hint_diagnostics.hpp"
#include "tg3ds/ui/local_store.hpp"

namespace tg3ds::app {
struct AppControllerTestAccess {
    static void seed(AppController& c) {
        c.session_.user_id = 1;
        c.session_.api_id = 1;
        c.histories_.assign(1, {});
        c.history_loaded_.assign(1, true);
        c.history_complete_.assign(1, false);
        c.unread_counts_.assign(1, 0);
        c.dialog_previews_.assign(1, {});
        c.read_inbox_max_ids_.assign(1, 0);
        c.server_read_inbox_max_ids_.assign(1, 0);
        c.read_outbox_max_ids_.assign(1, 0);
        c.read_report_due_us_.assign(1, 0);
        c.has_update_state_ = true;
        c.update_state_ = {100, 0, 1700000000, 10, 0};
        c.model_.phase = AppPhase::Ready;
        mtproto::ApiUser user;
        user.id = 42;
        user.first_name = "Synthetic peer";
        user.has_access_hash = true;
        user.access_hash = 7;
        c.ensure_user_dialog(user);
        c.history_loaded_[1] = true;
        c.recent_dialog_peers_.push_back({mtproto::ApiPeerKind::User, 42, 7});
        c.rebuild_model();
    }

    struct Loopback {
        AppController& controller;
        int listener = -1;
        int peer = -1;
        explicit Loopback(AppController& c) : controller(c) {
            listener = socket(AF_INET, SOCK_STREAM, 0);
            assert(listener >= 0);
            sockaddr_in address {};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            assert(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
            socklen_t size = sizeof(address);
            assert(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) == 0);
            assert(listen(listener, 1) == 0);
            c.session_.server_address = "127.0.0.1";
            c.session_.port = ntohs(address.sin_port);
            c.session_.dc_id = 2;
            c.runtime_state_.session_id = 12345;
            c.connection_ = std::make_unique<mtproto::Connection>(c.session_, c.runtime_state_);
            std::string error;
            assert(c.connection_->start(error));
            peer = accept(listener, nullptr, nullptr);
            assert(peer >= 0);
            c.connection_->pump();
            assert(c.connection_->phase() == mtproto::ConnectionPhase::Open);
            c.api_initialized_ = true;
        }
        ~Loopback() {
            controller.connection_->close();
            close(peer);
            close(listener);
        }
    };

    static void seq_replays(const std::string& base) {
        AppController c(base + ".session", base);
        seed(c);
        c.recent_pinned_peers_ = c.recent_dialog_peers_;
        mtproto::ApiUpdate pin;
        pin.kind = mtproto::ApiUpdateKind::DialogPinned;
        pin.peer = {mtproto::ApiPeerType::User, 42};
        mtproto::UpdatesResult update;
        update.seq = 11;
        update.date = 1700000011;
        update.updates = {pin};
        c.apply_updates(update);
        assert(c.update_state_.seq == 11 && c.recent_pinned_peers_.empty());

        pin.pinned = true;
        for (const auto seq : {10, 11}) {
            update.seq = seq;
            update.date = 1700000999;
            update.updates = {pin};
            c.apply_updates(update);
            assert(c.recent_pinned_peers_.empty());
            assert(c.update_state_.seq == 11 && c.update_state_.date == 1700000011);
            assert(!c.update_sync_again_);
        }
        // An overlapping updatesCombined still contains an independent
        // account pts event. Reject the old pin but retain the new message.
        mtproto::ApiUpdate message;
        message.kind = mtproto::ApiUpdateKind::NewMessage;
        message.message.id = 50;
        message.message.peer = pin.peer;
        message.message.timestamp = 1700000012;
        message.message.text = "independent pts";
        message.pts = 101;
        message.pts_count = 1;
        update.seq_start = 10;
        update.seq = 12;
        update.updates = {pin, message};
        c.apply_updates(update);
        assert(c.recent_pinned_peers_.empty() && c.update_state_.seq == 11);
        assert(c.update_state_.pts == 101 && c.histories_[1].back().id == 50);
        cache::DialogCacheSnapshot disk;
        std::string error;
        assert(cache::load_dialog_cache(base + ".dialogs", 1, disk, error));
        assert(disk.recent_pinned_peers.empty() && disk.update_state.seq == 11);
        assert(disk.histories[1].back().id == 50 && disk.update_state.pts == 101);

        // Channel pts remain independent as well, even in a stale container.
        mtproto::ApiContact channel;
        channel.peer = {mtproto::ApiPeerKind::Channel, 99, 8};
        channel.title = "Synthetic channel";
        channel.from_dialogs = true;
        c.contacts_.push_back(channel);
        c.append_canonical_slot();
        c.history_loaded_.back() = true;
        c.seed_channel_update_state(99, 70);
        message.channel_scoped = true;
        message.channel_id = 99;
        message.message.peer = {mtproto::ApiPeerType::Channel, 99};
        message.pts = 71;
        update.updates = {pin, message};
        c.apply_updates(update);
        assert(c.channel_update_state(99)->pts == 71);
        assert(c.histories_[2].back().id == 50 && c.recent_pinned_peers_.empty());

        // A pending difference cannot make an old seq pin become current.
        c.updates_request_id_ = 789;
        update.updates = {pin};
        c.apply_updates(update);
        assert(c.recent_pinned_peers_.empty());
        c.updates_request_id_ = 0;
        c.update_sync_again_ = false;
        update.seq = update.seq_start = 0;
        update.updates = {pin};
        c.apply_updates(update);
        assert(c.recent_pinned_peers_.size() == 1);
        update.seq = update.seq_start = 12;
        update.updates.front().pinned = false;
        c.apply_updates(update);
        assert(c.update_state_.seq == 12 && c.recent_pinned_peers_.empty());
        std::cout << "seq: old/duplicate/combined ignored; independent account/channel pts, seq0 and next seq preserved\n";
    }

    static CloudDraftRecord draft() {
        CloudDraftRecord value;
        value.dialog_id = 42;
        value.known = value.registered = value.dirty = true;
        value.local.state.text = "synthetic local draft";
        value.local.state.cursor = value.local.state.text.size();
        return value;
    }

    static void logout_drafts(const std::string& base) {
        AppController c(base + ".session", base);
        seed(c);
        c.reconcile_cloud_context();
        c.model_.cloud_drafts = {draft()};
        assert(c.persist_cloud_drafts());
        const auto path = base + ".draft-sync";
        assert(save_cloud_drafts(path + ".previous", 1, {draft()}));
        assert(save_cloud_drafts(path + ".rejected", 1, {draft()}));
        assert(save_cloud_drafts(path + ".tmp", 1, {draft()}));
        c.complete_logout();
        assert(c.session_.user_id == 0);
        for (const char* suffix : {"", ".previous", ".rejected", ".tmp"})
            assert(access((path + suffix).c_str(), F_OK) != 0);
        c.reconcile_cloud_context();
        c.session_.user_id = 1;
        c.reconcile_cloud_context();
        assert(c.cloud_storage_ok_ && c.model_.cloud_drafts.empty());
        std::cout << "logout: all local cloud draft generations removed; no resurrection on same-account login\n";
    }

    static void account_switch(const std::string& base) {
        AppController c(base + ".session", base);
        seed(c);
        const auto path = base + ".draft-sync";
        assert(save_cloud_drafts(path, 1, {draft()}));
        c.reconcile_cloud_context();
        c.session_.user_id = 2;
        c.reconcile_cloud_context();
        assert(c.cloud_storage_ok_ && c.model_.cloud_drafts.empty());
        Loopback connection(c);
        c.cloud_due_us_ = 0;
        c.pump_cloud_drafts();
        assert(c.cloud_request_ != 0 && !c.cloud_saving_);
        std::vector<CloudDraftRecord> saved;
        assert(load_cloud_drafts(path, 1, saved) && saved.size() == 1);
        CloudDraftLoadStatus status;
        assert(!load_cloud_drafts(path, 2, saved, &status));
        assert(status == CloudDraftLoadStatus::ForeignAccount && saved.empty());

        // Corrupt own primary + foreign fallback must not masquerade as a
        // clean account switch and permit overwriting unsynced text.
        assert(save_cloud_drafts(path + ".previous", 1, {draft()}));
        { std::ofstream corrupt(path, std::ios::binary | std::ios::trunc); corrupt << "damaged current account"; }
        assert(!load_cloud_drafts(path, 2, saved, &status));
        assert(status == CloudDraftLoadStatus::Unreadable && saved.empty());
        assert(std::remove(path.c_str()) == 0);
        assert(!load_cloud_drafts(path, 2, saved, &status));
        assert(status == CloudDraftLoadStatus::ForeignAccount);
        std::cout << "cloud account switch: starts getAllDrafts, preserves old store, distinguishes corrupted primary\n";
    }

    static void portable_hint_diagnostics(const std::string& base) {
        AppController c(base + ".session", base);
        ui::hint_diagnostics::clear();
        ui::hint_diagnostics::record("A", "Synthetic action");
        ui::hint_diagnostics::record("A", "Synthetic action");
        assert(ui::hint_diagnostics::entries().size() == 1);
        c.suspended_ = true;
        c.pump();
        assert(c.logged_dropped_hints_ == 1);
        c.pump();
        assert(c.logged_dropped_hints_ == 1);
        ui::hint_diagnostics::clear();
        std::cout << "portable hint diagnostics: renderer-independent store visible to controller\n";
    }

    static void run(const std::string& base) {
        seq_replays(base + "/seq");
        logout_drafts(base + "/logout");
        account_switch(base + "/account");
        portable_hint_diagnostics(base + "/hints");
    }
};
}  // namespace tg3ds::app

int main() {
    char directory[] = "/tmp/tg3ds-preprod-reliability.XXXXXX";
    assert(mkdtemp(directory));
    tg3ds::app::AppControllerTestAccess::run(directory);
}
