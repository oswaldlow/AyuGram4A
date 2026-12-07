#include <algorithm>
#include <cstring>

#include "tg3ds/calls/fingerprint.hpp"
#include "tg3ds/calls/session.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/platform/slow_trace.hpp"

namespace tg3ds::calls {
const char* call_phase_label(CallPhase p) {
    switch (p) {
        case CallPhase::Idle:
            return "";
        case CallPhase::Incoming:
            return "Incoming audio call";
        case CallPhase::Preparing:
            return "Preparing secure call…";
        case CallPhase::Dialing:
            return "Calling…";
        case CallPhase::Ringing:
            return "Ringing…";
        case CallPhase::Exchanging:
            return "Exchanging keys…";
        case CallPhase::Connecting:
            return "Connecting audio…";
        case CallPhase::Active:
            return "Audio call";
        case CallPhase::Ended:
            return "Call ended";
        case CallPhase::Failed:
            return "Call failed";
    }
    return "";
}
CallSession::CallSession(Sender sender) : sender_(std::move(sender)) {}
CallSession::~CallSession() = default;
void CallSession::state(CallPhase phase, std::string detail) {
    if (view_.phase != phase || view_.detail != detail) {
        platform::record_diagnostic_event(
            (std::string("call/state ") + call_phase_label(phase) + " " + detail).c_str(),
            static_cast<int>(phase));
        view_.phase = phase;
        view_.detail = std::move(detail);
        ++view_.revision;
    }
}
void CallSession::reset() {
    const auto revision = view_.revision + 1;
    view_ = {};
    view_.revision = revision;
    // An old request may still succeed after cancellation. Keep only its
    // bounded correlation record, never let it own the next call's state.
    for (auto& pending : pending_) pending.second.retired = true;
    if (worker_) {
        worker_->stop();
        retiring_worker_ = std::move(worker_);
    }
    account_ = peer_ = peer_hash_ = id_ = hash_ = fingerprint_ = 0;
    public_.clear();
    commitment_.clear();
    peer_public_.clear();
    relays_.clear();
    early_calls_.clear();
    started_ = connected_ = 0;
    outgoing_ = accepted_ = request_sent_ = finish_sent_ = key_ready_ = media_started_ = false;
}
bool CallSession::send(Rpc kind, const Bytes& body, std::uint64_t now) {
    if (body.empty() || pending_.size() >= 32) return false;
    std::int64_t request = 0;
    if (!sender_(body, request) || !request) return false;
    pending_[request] = {kind, now, false, account_, peer_};
    if (kind != Rpc::Signal)
        platform::record_diagnostic_event("call/rpc-send", static_cast<int>(kind));
    return true;
}
bool CallSession::begin_keys(std::uint64_t now) {
    if (worker_) return false;
    if (retiring_worker_ && !retiring_worker_->done()) {
        state(CallPhase::Preparing, "Finishing previous call…");
        return true;
    }
    retiring_worker_.reset();
    worker_ = std::make_unique<CallWorker>(outgoing_);
    // Mute can be selected while the previous worker is still retiring.
    // Apply it before any key/media command reaches this new worker.
    worker_->mute(view_.muted);
    if (!worker_->running() || !send(Rpc::Dh, request_dh_config(), now)) {
        end(CallPhase::Failed, "Could not start secure call", now, false);
        return false;
    }
    state(CallPhase::Preparing);
    return true;
}
bool CallSession::dial(std::int64_t account, std::int64_t user, std::int64_t access_hash,
                       std::string title, std::uint64_t now) {
    if (view_.active() || !account || user <= 0 || user == account || !access_hash) return false;
    reset();
    account_ = account;
    peer_ = user;
    peer_hash_ = access_hash;
    outgoing_ = true;
    started_ = now;
    view_.outgoing = true;
    view_.peer_id = user;
    view_.title = std::move(title);
    return begin_keys(now);
}
void CallSession::report_start_error(std::string title, std::string detail) {
    if (view_.active()) return;
    view_.title = std::move(title);
    state(CallPhase::Failed, std::move(detail));
}
bool CallSession::accept(std::uint64_t now) {
    if (view_.phase != CallPhase::Incoming || accepted_ || !id_ || !hash_) return false;
    accepted_ = true;
    started_ = now;
    return begin_keys(now);
}
void CallSession::end(CallPhase phase, std::string detail, std::uint64_t now, bool notify) {
    const auto old = view_.phase;
    for (auto& pending : pending_) pending.second.retired = true;
    if (worker_) worker_->stop();
    if (connected_) view_.duration_seconds = static_cast<std::uint32_t>((now - connected_) / 1000);
    state(phase, std::move(detail));
    if (notify && id_ && hash_) {
        const auto reason = old == CallPhase::Incoming   ? DiscardReason::Busy
                            : phase == CallPhase::Failed ? DiscardReason::Disconnect
                            : !connected_ && outgoing_   ? DiscardReason::Missed
                                                         : DiscardReason::Hangup;
        const auto route = worker_ ? worker_->status().relay_id : 0;
        (void)send(Rpc::Discard, discard_call(id_, hash_, view_.duration_seconds, reason, route),
                   now);
    }
}
void CallSession::hangup(std::uint64_t now) {
    if (view_.active()) end(CallPhase::Ended, "", now, true);
}
void CallSession::close() {
    if (!view_.active()) state(CallPhase::Idle);
}
void CallSession::toggle_mute() {
    if (!view_.active() || view_.phase == CallPhase::Incoming) return;
    view_.muted = !view_.muted;
    ++view_.revision;
    if (worker_) worker_->mute(view_.muted);
}
void CallSession::disconnect() {
    if (view_.active())
        end(CallPhase::Failed, "Connection closed", platform::monotonic_time_microseconds() / 1000,
            false);
    if (worker_) worker_->stop();
    pending_.clear();
}
void CallSession::phone(const PhoneCall& call, std::uint64_t now, bool bind_request) {
    platform::record_diagnostic_event("call/phone-update", static_cast<int>(call.phase));
    if (call.phase == PhonePhase::Discarded) {
        if (call.id == id_ && view_.active())
            end(CallPhase::Ended,
                call.reason == DiscardReason::Busy     ? "Busy"
                : call.reason == DiscardReason::Missed ? "No answer"
                                                       : "",
                now, false);
        return;
    }
    if (call.phase == PhonePhase::Empty || call.phase == PhonePhase::Requested) return;
    if (call.admin_id != (outgoing_ ? account_ : peer_) ||
        call.participant_id != (outgoing_ ? peer_ : account_) || !call.id || !call.access_hash)
        return;
    if (!id_) {
        if (!outgoing_ || !request_sent_) return;
        if (!bind_request) {
            // Pushes can beat requestCall's reply. Defer them until its id
            // disambiguates a late old attempt to the same recipient.
            if (view_.active() && early_calls_.size() < 8) early_calls_.push_back(call);
            return;
        }
        id_ = call.id;
        hash_ = call.access_hash;
    }
    if (call.id != id_ || call.access_hash != hash_) return;
    if (!view_.active()) return;
    if (!call.supports_audio()) {
        end(CallPhase::Failed, "No compatible audio protocol", now, true);
        return;
    }
    if (call.phase == PhonePhase::Waiting) {
        if (outgoing_ && !finish_sent_)
            state(call.receive_date ? CallPhase::Ringing : CallPhase::Dialing);
        return;
    }
    if (call.phase == PhonePhase::Accepted && outgoing_) {
        if (finish_sent_) {
            if (call.public_value != peer_public_)
                end(CallPhase::Failed, "Call public key changed", now, true);
            return;
        }
        peer_public_ = call.public_value;
        finish_sent_ = true;
        state(CallPhase::Exchanging);
        if (!worker_ || !worker_->finish(peer_public_, {}, false, 0))
            end(CallPhase::Failed, "Could not verify call key", now, true);
    } else if (call.phase == PhonePhase::Ready) {
        if (!outgoing_ && !accepted_) {
            end(CallPhase::Ended, "Answered on another device", now, false);
            return;
        }
        if (outgoing_) {
            if (!key_ready_ || call.fingerprint != fingerprint_) {
                end(CallPhase::Failed, "Call key fingerprint mismatch", now, true);
                return;
            }
            if (!media_started_) {
                relays_ = call.relays;
                media_started_ = true;
                state(CallPhase::Connecting);
                if (!worker_->start_media(relays_))
                    end(CallPhase::Failed, "Could not start call audio", now, true);
            }
        } else {
            if (finish_sent_) {
                if (call.public_value != peer_public_ || call.fingerprint != fingerprint_)
                    end(CallPhase::Failed, "Call key changed", now, true);
                return;
            }
            peer_public_ = call.public_value;
            fingerprint_ = call.fingerprint;
            relays_ = call.relays;
            finish_sent_ = true;
            state(CallPhase::Exchanging);
            if (!worker_ || !worker_->finish(peer_public_, commitment_, true, fingerprint_))
                end(CallPhase::Failed, "Could not verify call key", now, true);
        }
    }
}
void CallSession::updates(const PhoneUpdates& updates, std::int64_t account,
                          std::int64_t unix_seconds, std::uint64_t now) {
    if (account_ && account_ != account) disconnect();
    for (const auto& call : updates.calls) {
        if (call.phase == PhonePhase::Requested) {
            if (!call.supports_audio() || call.participant_id != account ||
                call.admin_id == account || call.admin_id <= 0 || call.public_value.size() != 32 ||
                !call.id || !call.access_hash || unix_seconds - call.date > 90 ||
                call.date - unix_seconds > 30)
                continue;
            if (view_.active()) {
                if (call.id != id_)
                    (void)send(Rpc::Discard,
                               discard_call(call.id, call.access_hash, 0, DiscardReason::Busy, 0),
                               now);
                continue;
            }
            // Ignore duplicates of a call that we already declined or ended.
            if (call.id == id_) continue;
            reset();
            account_ = account;
            peer_ = call.admin_id;
            id_ = call.id;
            hash_ = call.access_hash;
            commitment_ = call.public_value;
            started_ = now;
            view_.peer_id = peer_;
            view_.title = "Telegram user " + std::to_string(peer_);
            state(CallPhase::Incoming);
            (void)send(Rpc::Received, received_call(id_, hash_), now);
        } else
            phone(call, now);
    }
    for (const auto& signal : updates.signals)
        if (signal.id == id_ && worker_ && view_.active()) {
            if (!worker_->receive_signaling(signal.data)) {
                end(CallPhase::Failed, "Call signaling queue full", now, true);
                break;
            }
        }
}
bool CallSession::rpc_result(std::int64_t request, const Bytes& body, const std::string& error,
                             std::uint64_t now) {
    const auto found = pending_.find(request);
    if (found == pending_.end()) return false;
    const auto pending = found->second;
    const auto kind = pending.kind;
    if (kind != Rpc::Signal || !error.empty())
        platform::record_diagnostic_event((std::string("call/rpc-result ") + error).c_str(),
                                          static_cast<int>(kind));
    if (kind != Rpc::Signal && body.size() >= 4) {
        const auto constructor = std::uint32_t(body[0]) | (std::uint32_t(body[1]) << 8) |
                                 (std::uint32_t(body[2]) << 16) | (std::uint32_t(body[3]) << 24);
        platform::record_diagnostic_event("call/rpc-constructor", constructor);
    }
    pending_.erase(found);
    if (pending.retired) {
        platform::record_diagnostic_event("call/retired-reply", static_cast<int>(kind));
        if (kind == Rpc::Request && error.empty()) {
            PhoneUpdates parsed;
            if (parse_phone_updates(body, parsed))
                for (const auto& call : parsed.calls)
                    if (call.id && call.access_hash && call.admin_id == pending.account &&
                        call.participant_id == pending.peer && call.phase != PhonePhase::Discarded)
                        (void)send(
                            Rpc::Discard,
                            discard_call(call.id, call.access_hash, 0, DiscardReason::Missed, 0),
                            now);
        }
        return true;
    }
    if (!error.empty()) {
        if (view_.active() && kind != Rpc::Discard && kind != Rpc::Received) {
            std::string detail =
                error == "USER_PRIVACY_RESTRICTED"        ? "This user does not accept calls"
                : error == "PARTICIPANT_VERSION_OUTDATED" ? "No compatible call protocol"
                : error == "USER_IS_BLOCKED"              ? "This account is blocked"
                : error == "CALL_ALREADY_ACCEPTED"        ? "Answered on another device"
                                                          : error;
            end(CallPhase::Failed, std::move(detail), now, kind != Rpc::Request);
        }
        return true;
    }
    if (kind == Rpc::Request || kind == Rpc::Accept || kind == Rpc::Confirm) {
        PhoneUpdates parsed;
        if (!parse_phone_updates(body, parsed) || parsed.calls.empty()) {
            if (view_.active()) end(CallPhase::Failed, "Invalid call response", now, true);
            return true;
        }
        for (const auto& call : parsed.calls) phone(call, now, kind == Rpc::Request);
        if (kind == Rpc::Request && id_) {
            const auto early = std::move(early_calls_);
            early_calls_.clear();
            for (const auto& call : early)
                if (call.id == id_) phone(call, now);
        }
    } else if (kind == Rpc::Dh && view_.active()) {
        DhConfig config;
        if (!parse_dh_config(body, config) || !worker_ || !worker_->generate(std::move(config)))
            end(CallPhase::Failed, "Invalid call key parameters", now, true);
    }
    return true;
}
void CallSession::rpc_retried(std::int64_t old_id, std::int64_t new_id) {
    const auto i = pending_.find(old_id);
    if (i != pending_.end()) {
        pending_[new_id] = i->second;
        pending_.erase(i);
    }
}
void CallSession::pump(std::uint64_t now) {
    if (retiring_worker_ && retiring_worker_->done()) retiring_worker_.reset();
    if (!worker_ && !retiring_worker_ && view_.phase == CallPhase::Preparing) (void)begin_keys(now);
    if (worker_) {
        WorkerEvent event;
        for (unsigned i = 0; i < 4 && worker_->pop_event(event); ++i) {
            if (event.kind != WorkerEventKind::Signaling)
                platform::record_diagnostic_event("call/worker-event",
                                                  static_cast<int>(event.kind));
            if (!view_.active()) continue;
            if (event.kind == WorkerEventKind::PublicKey) {
                public_ = std::move(event.data);
                if (outgoing_) {
                    std::int32_t random = 0;
                    if (!platform::secure_random(reinterpret_cast<std::uint8_t*>(&random),
                                                 sizeof(random)) ||
                        !random) {
                        end(CallPhase::Failed, "Call random source unavailable", now, true);
                        continue;
                    }
                    if (!send(Rpc::Request, request_call(peer_, peer_hash_, random, event.digest),
                              now)) {
                        end(CallPhase::Failed, "Could not place call", now, false);
                        continue;
                    }
                    request_sent_ = true;
                    state(CallPhase::Dialing);
                } else {
                    if (!send(Rpc::Accept, accept_call(id_, hash_, public_), now)) {
                        end(CallPhase::Failed, "Could not accept call", now, true);
                        continue;
                    }
                    state(CallPhase::Exchanging);
                }
            } else if (event.kind == WorkerEventKind::SharedKey) {
                fingerprint_ = event.fingerprint;
                key_ready_ = true;
                view_.verification = verification_emoji(event.digest);
                ++view_.revision;
                if (outgoing_) {
                    if (!send(Rpc::Confirm, confirm_call(id_, hash_, public_, fingerprint_), now))
                        end(CallPhase::Failed, "Could not confirm call", now, true);
                } else {
                    media_started_ = true;
                    state(CallPhase::Connecting);
                    if (!worker_->start_media(relays_))
                        end(CallPhase::Failed, "Could not start call audio", now, true);
                }
            } else if (event.kind == WorkerEventKind::Signaling) {
                if (!send(Rpc::Signal, send_signaling(id_, hash_, event.data), now))
                    end(CallPhase::Failed, "Could not send call signaling", now, true);
            } else if (event.kind == WorkerEventKind::Connected) {
                connected_ = now;
                state(CallPhase::Active);
            } else if (event.kind == WorkerEventKind::Failed)
                end(CallPhase::Failed, event.error, now, true);
        }
        if (worker_->done() && view_.active())
            end(CallPhase::Failed, "Call worker stopped", now, true);
        if (view_.phase == CallPhase::Active) {
            const auto status = worker_->status();
            const auto seconds = static_cast<std::uint32_t>((now - connected_) / 1000);
            if (view_.duration_seconds != seconds || view_.remote_muted != status.remote_muted) {
                view_.duration_seconds = seconds;
                view_.remote_muted = status.remote_muted;
                ++view_.revision;
            }
        }
    }
    if (view_.active() && view_.phase != CallPhase::Active && now - started_ > 60000)
        end(CallPhase::Ended, "No answer", now, true);
    // end() can enqueue discardCall, so collect expirations before mutating.
    bool timed_out = false, request_timed_out = false;
    for (auto i = pending_.begin(); i != pending_.end();) {
        const auto age = now >= i->second.sent ? now - i->second.sent : 0;
        if (age <= 30000) {
            ++i;
            continue;
        }
        const auto kind = i->second.kind;
        if (!i->second.retired && kind != Rpc::Discard && kind != Rpc::Received) {
            timed_out = true;
            request_timed_out |= kind == Rpc::Request;
        }
        if (kind == Rpc::Request && age < 90000) {
            i->second.retired = true;
            ++i;
        } else
            i = pending_.erase(i);
    }
    if (timed_out && view_.active())
        end(CallPhase::Failed,
            request_timed_out ? "Call request timed out" : "Call signaling timed out", now, true);
}
}  // namespace tg3ds::calls
