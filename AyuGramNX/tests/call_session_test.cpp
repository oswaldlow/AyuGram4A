#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cassert>
#include <chrono>
#include <deque>
#include <iostream>
#include <map>
#include <thread>

#include "call_test_gzip.hpp"
#include "tg3ds/calls/known_dh_prime.hpp"
#include "tg3ds/calls/session.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/platform/network.hpp"
using namespace tg3ds::calls;
using tg3ds::mtproto::TlReader;
using tg3ds::mtproto::TlWriter;
std::uint64_t now() { return tg3ds::platform::monotonic_time_microseconds() / 1000; }
std::int64_t unix_now() { return tg3ds::platform::unix_time_microseconds() / 1000000; }
Bytes config() {
    TlWriter w;
    w.put_u32(0x2c221edd);
    w.put_i32(3);
    w.put_bytes(Bytes(kTelegramDhPrime.begin(), kTelegramDhPrime.end()));
    w.put_i32(1);
    w.put_bytes(Bytes(256, 55));
    return w.take();
}
void protocol(TlWriter& w) {
    w.put_u32(0xfc878fc8);
    w.put_u32(2);
    w.put_i32(65);
    w.put_i32(92);
    w.put_u32(0x1cb5c415);
    w.put_i32(1);
    w.put_string("2.7.7");
}
PhoneCall call(PhonePhase phase) {
    PhoneCall c;
    c.phase = phase;
    c.id = 77;
    c.access_hash = 99;
    c.admin_id = 11;
    c.participant_id = 22;
    c.date = static_cast<std::int32_t>(unix_now());
    c.min_layer = 65;
    c.max_layer = 92;
    c.reflector = true;
    c.versions = {"2.7.7"};
    return c;
}
Bytes boxed(const PhoneCall& c) {
    TlWriter w;
    w.put_u32(0xec82e140);
    w.put_u32(c.phase == PhonePhase::Ready ? 0x30535af5 : 0xc5226f17);
    w.put_u32(0);
    w.put_i64(c.id);
    w.put_i64(c.access_hash);
    w.put_i32(c.date);
    w.put_i64(c.admin_id);
    w.put_i64(c.participant_id);
    if (c.phase == PhonePhase::Ready) {
        w.put_bytes(c.public_value);
        w.put_i64(c.fingerprint);
    }
    protocol(w);
    if (c.phase == PhonePhase::Ready) {
        w.put_u32(0x1cb5c415);
        w.put_i32(c.relays.size());
        for (const auto& r : c.relays) {
            w.put_u32(0x9cc123c7);
            w.put_u32(0);
            w.put_i64(r.id);
            w.put_string(r.ip);
            w.put_string("");
            w.put_i32(r.port);
            w.put_bytes(Bytes(r.tag.begin(), r.tag.end()));
        }
        w.put_i32(c.date);
    }
    w.put_u32(0x1cb5c415);
    w.put_i32(0);
    return w.take();
}
struct Request {
    unsigned side;
    std::int64_t id;
    Bytes body;
};
int main() {
    // Cancellation while DH RPC is in flight must never place a call later.
    {
        std::deque<Bytes> sent;
        CallSession s([&](const Bytes& p, std::int64_t& id) {
            sent.push_back(p);
            id = sent.size();
            return true;
        });
        assert(s.dial(11, 22, 123, "Bob", now()));
        assert(sent.size() == 1);
        s.hangup(now());
        assert(s.rpc_result(1, config(), {}, now()));
        for (int i = 0; i < 20; ++i) {
            s.pump(now());
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        assert(sent.size() == 1 && s.view().phase == CallPhase::Ended);
    }
    // Cancellation after requestCall, before its id arrives, must discard the late call.
    {
        std::deque<Bytes> sent;
        CallSession s([&](const Bytes& p, std::int64_t& id) {
            sent.push_back(p);
            id = sent.size();
            return true;
        });
        assert(s.dial(11, 22, 123, "Bob", now()));
        assert(s.rpc_result(1, config(), {}, now()));
        const auto deadline = now() + 3000;
        while (sent.size() < 2 && now() < deadline) {
            s.pump(now());
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        assert(sent.size() == 2);
        s.hangup(now());
        assert(s.rpc_result(2, boxed(call(PhonePhase::Waiting)), {}, now()));
        assert(sent.size() == 3);
        TlReader r(sent.back());
        std::uint32_t ctor = 0;
        assert(r.get_u32(ctor) && ctor == 0xb2cbc1c0);
        assert(s.view().phase == CallPhase::Ended);
    }
    // Request timeout must not lock out a new attempt. Late success/error,
    // pushes and deadlines from the old attempt cannot mutate the new one.
    for (const auto next_peer : {std::int64_t(22), std::int64_t(33)}) {
        std::deque<Bytes> sent;
        CallSession s([&](const Bytes& p, std::int64_t& id) {
            sent.push_back(p);
            id = sent.size();
            return true;
        });
        assert(s.dial(11, 22, 123, "Bob", now()));
        assert(s.rpc_result(1, config(), {}, now()));
        const auto deadline = now() + 3000;
        while (sent.size() < 2 && now() < deadline) {
            s.pump(now());
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        assert(sent.size() == 2);
        const auto expired = now() + 31000;
        s.pump(expired);
        assert(s.view().phase == CallPhase::Failed);
        s.close();
        // No grace-period sleep before this click, even while the worker exits.
        assert(s.dial(11, next_peer, 456, "Next", expired));
        assert(s.view().phase == CallPhase::Preparing);
        // A late push cannot bind a new attempt, even to the same recipient.
        s.updates({{call(PhonePhase::Waiting)}, {}}, 11, unix_now(), expired);
        assert(s.view().phase == CallPhase::Preparing);
        assert(s.rpc_result(2, boxed(call(PhonePhase::Waiting)), {}, expired));
        assert(s.view().phase == CallPhase::Preparing && s.view().peer_id == next_peer);
        TlReader discard(sent.back());
        std::uint32_t ctor = 0;
        assert(discard.get_u32(ctor) && ctor == 0xb2cbc1c0);
        const auto discard_id = sent.size();
        assert(s.rpc_result(discard_id, {}, "PHONE_CALL_INVALID", expired));
        assert(s.view().phase == CallPhase::Preparing);
        for (int i = 0; i < 30; ++i) {
            s.pump(expired);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        std::size_t dh_id = 0;
        for (std::size_t i = 2; i < sent.size(); ++i) {
            TlReader r(sent[i]);
            assert(r.get_u32(ctor));
            if (ctor == 0x26cf8950) dh_id = i + 1;
        }
        assert(dh_id);
        assert(s.rpc_result(dh_id, config(), {}, expired));
        const auto second_deadline = now() + 3000;
        while (s.view().phase == CallPhase::Preparing && now() < second_deadline) {
            s.pump(expired);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        assert(s.view().phase == CallPhase::Dialing);
        auto next = call(PhonePhase::Waiting);
        next.id = 88;
        next.participant_id = next_peer;
        auto answered = next;
        answered.receive_date = static_cast<std::int32_t>(unix_now());
        s.updates({{answered}, {}}, 11, unix_now(), expired);
        assert(s.view().phase == CallPhase::Dialing);
        assert(s.rpc_result(sent.size(), boxed(next), {}, expired));
        assert(s.view().phase == CallPhase::Ringing);
        s.hangup(expired);
        assert(s.view().phase == CallPhase::Ended);
    }
    // A key RPC timeout and an immediate second click must also recover;
    // the stale DH response cannot start a request on behalf of the old call.
    {
        std::deque<Bytes> sent;
        CallSession s([&](const Bytes& p, std::int64_t& id) {
            sent.push_back(p);
            id = sent.size();
            return true;
        });
        const auto t = now();
        assert(s.dial(11, 22, 123, "Bob", t));
        s.hangup(t);
        s.close();
        assert(s.dial(11, 33, 456, "Carol", t));
        assert(s.rpc_result(1, config(), {}, t));
        for (int i = 0; i < 30; ++i) {
            s.pump(t);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        assert(sent.size() == 2 && s.view().phase == CallPhase::Preparing);
        assert(s.rpc_result(2, {}, "CONNECTION_NOT_INITED", t));
        assert(s.view().phase == CallPhase::Failed);
        s.close();
        assert(s.dial(11, 22, 123, "Bob", t));
        assert(s.view().phase == CallPhase::Preparing);
    }
    // Incoming calls never generate a DH key or capture audio until accepted.
    {
        unsigned sent = 0;
        CallSession s([&](const Bytes&, std::int64_t& id) {
            id = ++sent;
            return true;
        });
        auto incoming = call(PhonePhase::Requested);
        incoming.public_value = Bytes(32, 7);
        s.updates({{incoming}, {}}, 22, unix_now(), now());
        assert(sent == 1 && s.view().phase == CallPhase::Incoming);
        s.updates({{incoming}, {}}, 22, unix_now(), now());
        assert(sent == 1);
        s.hangup(now());
        assert(sent == 2);
        s.updates({{incoming}, {}}, 22, unix_now(), now());
        assert(sent == 2 && s.view().phase == CallPhase::Ended);
    }
    // Answering elsewhere dismisses the ring without sending a discard that
    // would disconnect that other device's call.
    {
        unsigned sent = 0;
        CallSession s([&](const Bytes&, std::int64_t& id) {
            id = ++sent;
            return true;
        });
        auto incoming = call(PhonePhase::Requested);
        incoming.public_value = Bytes(32, 7);
        s.updates({{incoming}, {}}, 22, unix_now(), now());
        s.updates({{call(PhonePhase::Ready)}, {}}, 22, unix_now(), now());
        assert(sent == 1 && s.view().phase == CallPhase::Ended);
        assert(s.view().detail == "Answered on another device");
    }
    const int relay_socket = socket(AF_INET, SOCK_DGRAM, 0);
    assert(relay_socket >= 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(relay_socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    socklen_t length = sizeof(address);
    assert(getsockname(relay_socket, reinterpret_cast<sockaddr*>(&address), &length) == 0);
    assert(fcntl(relay_socket, F_SETFL, O_NONBLOCK) == 0);
    std::deque<Request> requests;
    std::int64_t next_id = 10;
    auto sender = [&](unsigned side) {
        return [&, side](const Bytes& body, std::int64_t& id) {
            id = ++next_id;
            requests.push_back({side, id, body});
            return true;
        };
    };
    CallSession a(sender(0)), b(sender(1));
    CallSession* sessions[] = {&a, &b};
    Bytes ga_hash, ga, gb;
    std::map<std::uint32_t, sockaddr_in> peers;
    unsigned audio_datagrams = 0;
    auto round = [&]() {
        a.pump(now());
        b.pump(now());
        for (unsigned count = 0; count < 32 && !requests.empty(); ++count) {
            auto q = std::move(requests.front());
            requests.pop_front();
            TlReader r(q.body);
            std::uint32_t ctor = 0, n = 0;
            assert(r.get_u32(ctor));
            std::int64_t id = 0, hash = 0;
            Bytes data;
            if (ctor == 0x26cf8950) {
                assert(sessions[q.side]->rpc_result(q.id, call_test_gzip(config()), {}, now()));
            } else if (ctor == 0x42ff96ed) {
                assert(q.side == 0);
                assert(r.get_u32(n) && r.get_u32(n) && r.get_i64(id) && r.get_i64(hash) &&
                       r.get_u32(n) && r.get_bytes(ga_hash));
                auto incoming = call(PhonePhase::Requested);
                incoming.public_value = ga_hash;
                assert(a.rpc_result(q.id, call_test_gzip(boxed(call(PhonePhase::Waiting))), {},
                                    now()));
                b.updates({{incoming}, {}}, 22, unix_now(), now());
                assert(b.accept(now()));
            } else if (ctor == 0x3bd2b4a0) {
                assert(q.side == 1);
                assert(r.get_u32(n) && r.get_i64(id) && r.get_i64(hash) && r.get_bytes(gb));
                assert(b.rpc_result(q.id, call_test_gzip(boxed(call(PhonePhase::Waiting))), {},
                                    now()));
                auto accepted = call(PhonePhase::Accepted);
                accepted.public_value = gb;
                a.updates({{accepted}, {}}, 11, unix_now(), now());
            } else if (ctor == 0x2efe1722) {
                assert(q.side == 0);
                std::int64_t fp = 0;
                assert(r.get_u32(n) && r.get_i64(id) && r.get_i64(hash) && r.get_bytes(ga) &&
                       r.get_i64(fp));
                auto ready = call(PhonePhase::Ready);
                ready.public_value = ga;
                ready.fingerprint = fp;
                RelayEndpoint relay;
                relay.id = 5;
                relay.ip = "127.0.0.1";
                relay.port = ntohs(address.sin_port);
                relay.server_id = 1;
                relay.tag.fill(5);
                ready.relays = {relay};
                assert(a.rpc_result(q.id, call_test_gzip(boxed(ready)), {}, now()));
                b.updates({{ready}, {}}, 22, unix_now(), now());
            } else if (ctor == 0xff7a9383) {
                assert(r.get_u32(n) && r.get_i64(id) && r.get_i64(hash) && r.get_bytes(data));
                sessions[1 - q.side]->updates({{}, {{77, data}}}, q.side == 0 ? 22 : 11, unix_now(),
                                              now());
                assert(sessions[q.side]->rpc_result(q.id, {0xb5, 0x75, 0x72, 0x99}, {}, now()));
            } else if (ctor == 0xb2cbc1c0) {
                auto ended = call(PhonePhase::Discarded);
                a.updates({{ended}, {}}, 11, unix_now(), now());
                b.updates({{ended}, {}}, 22, unix_now(), now());
                assert(sessions[q.side]->rpc_result(q.id, {}, {}, now()));
            } else if (ctor == 0x17d54f61) {
                assert(sessions[q.side]->rpc_result(q.id, {0xb5, 0x75, 0x72, 0x99}, {}, now()));
            } else
                assert(false);
        }
        for (unsigned count = 0; count < 100; ++count) {
            std::uint8_t packet[2048];
            sockaddr_in from{};
            socklen_t size = sizeof(from);
            const auto n = recvfrom(relay_socket, packet, sizeof(packet), 0,
                                    reinterpret_cast<sockaddr*>(&from), &size);
            if (n < 0) break;
            if (n < 24) continue;
            const auto le = [](const std::uint8_t* p) {
                return p[0] | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 |
                       std::uint32_t(p[3]) << 24;
            };
            const auto target = le(packet + 12);
            if (n == 40 && packet[16] == 255) {
                peers[target] = from;
                continue;
            }
            const auto found = peers.find(target);
            if (found == peers.end()) continue;
            assert(sendto(relay_socket, packet, n, 0,
                          reinterpret_cast<const sockaddr*>(&found->second),
                          sizeof(found->second)) == n);
            ++audio_datagrams;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    };
    assert(a.dial(11, 22, 123, "Bob", now()));
    const auto deadline = now() + 8000;
    while (now() < deadline &&
           (a.view().phase != CallPhase::Active || b.view().phase != CallPhase::Active)) {
        round();
        if (a.view().phase == CallPhase::Failed || b.view().phase == CallPhase::Failed) {
            std::cerr << "Call failure: " << a.view().detail << " / " << b.view().detail << "\n";
            assert(false);
        }
    }
    assert(a.view().phase == CallPhase::Active && b.view().phase == CallPhase::Active);
    assert(a.view().verification == b.view().verification);
    assert(!a.view().verification[0].empty());
    const auto until = now() + 1000;
    while (now() < until) round();
    assert(audio_datagrams > 50);
    a.toggle_mute();
    const auto mute_deadline = now() + 2000;
    while (now() < mute_deadline && !b.view().remote_muted) round();
    assert(a.view().muted && b.view().remote_muted);
    a.hangup(now());
    for (unsigned i = 0; i < 20; ++i) round();
    assert(a.view().phase == CallPhase::Ended && b.view().phase == CallPhase::Ended);
    a.close();
    b.close();
    assert(!a.view().visible() && !b.view().visible());
    close(relay_socket);
    std::cout << "CALL SESSION PASS: cancellation before/after request, late discard, no "
                 "auto-answer, actual workers and UDP through complete simulated Telegram "
                 "DH/accept/confirm/signaling, matching emoji, remote mute, hangup; datagrams="
              << audio_datagrams << "\n";
}
