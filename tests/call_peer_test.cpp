#include <arpa/inet.h>
#include <fcntl.h>
#if __has_include(<opus/opus.h>)
#include <opus/opus.h>
#else
#include <opus.h>
#endif
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cmath>
#include <iostream>

#include "tg3ds/calls/peer.hpp"
using namespace tg3ds::calls;
struct Socket {
    int fd = -1;
    sockaddr_in address{};
    Socket() {
        fd = socket(AF_INET, SOCK_DGRAM, 0);
        assert(fd >= 0);
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        assert(bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        socklen_t n = sizeof(address);
        assert(getsockname(fd, reinterpret_cast<sockaddr*>(&address), &n) == 0);
        assert(fcntl(fd, F_SETFL, O_NONBLOCK) == 0);
    }
    ~Socket() { close(fd); }
    void send(const sockaddr_in& to, const Bytes& bytes) {
        assert(sendto(fd, bytes.data(), bytes.size(), 0, reinterpret_cast<const sockaddr*>(&to),
                      sizeof(to)) == static_cast<ssize_t>(bytes.size()));
    }
    bool receive(Bytes& bytes) {
        unsigned char b[2048];
        auto n = recv(fd, b, sizeof(b), 0);
        if (n < 0) {
            assert(errno == EAGAIN || errno == EWOULDBLOCK);
            // The simulated media clock runs much faster than real time.
            // Allow the kernel to deliver loopback UDP before advancing it;
            // otherwise host scheduling can masquerade as 15s consent loss.
            fd_set ready;
            FD_ZERO(&ready);
            FD_SET(fd, &ready);
            timeval timeout{0, 1000};
            const auto available = select(fd + 1, &ready, nullptr, nullptr, &timeout);
            assert(available >= 0);
            if (!available) return false;
            n = recv(fd, b, sizeof(b), 0);
            assert(n >= 0);
        }
        bytes.assign(b, b + n);
        return true;
    }
};
void alternate_path_test() {
    Key key{};
    RelayEndpoint relay;
    relay.id = 7;
    relay.server_id = 1;
    relay.ip = "127.0.0.1";
    relay.port = 599;
    IceParameters local{"aliceUfrag", "alicePassword0123456789012", {}},
        remote{"bobsUfrag", "bobsPassword01234567890123", {relay_candidate({1, 2222, 599})}};
    CallPeer peer(key, true, {relay}, local, 1111, 123456);
    WireConnection signal(key, false, true), transport(key, false, false);
    assert(peer.start(1000));
    Bytes encrypted;
    assert(signal.send(ice_message(remote), 1000, encrypted));
    assert(peer.receive_signaling(encrypted, 1000));
    peer.tick(1000);
    Datagram d;
    Bytes payload;
    std::uint32_t sender = 0;
    bool writable = false;
    while (peer.pop_datagram(d)) {
        if (!relay_unwrap(relay, 2222, d.packet, sender, payload) || !is_stun(payload)) continue;
        StunBinding binding;
        assert(stun_authenticate(payload, remote.password, binding));
        assert(peer.receive_datagram(
            0,
            relay_wrap(relay, 2222, 1111,
                       stun_response(binding.transaction, remote.password, 0x7f000001, 599)),
            1010));
        writable = true;
    }
    assert(writable);
    assert(transport.send(media_state_message(false), 1020, encrypted));
    assert(peer.receive_datagram(0, relay_wrap(relay, 2222, 1111, encrypted), 1020));
    // A second interface must receive its own authenticated STUN response.
    StunTransaction tx{};
    tx[0] = 91;
    assert(peer.receive_datagram(
        0, relay_wrap(relay, 3333, 1111, stun_request(tx, remote, local, false, 987654, false)),
        1030));
    bool replied = false;
    while (peer.pop_datagram(d)) {
        if (!relay_unwrap(relay, 3333, d.packet, sender, payload) || !is_stun(payload)) continue;
        StunBinding binding;
        assert(stun_authenticate(payload, local.password, binding));
        replied |= binding.response && binding.transaction == tx;
    }
    assert(replied);
    CallAudio audio(false);
    AudioFrame pcm{}, heard{};
    for (unsigned i = 0; i < pcm.size(); ++i)
        pcm[i] = static_cast<std::int16_t>(7000 * std::sin(i * 0.13));
    Bytes rtp;
    assert(audio.encode(pcm, false, rtp));
    assert(transport.send(audio_message(rtp), 1040, encrypted));
    auto damaged = encrypted;
    damaged.back() ^= 1;
    assert(!peer.receive_datagram(0, relay_wrap(relay, 4444, 1111, damaged), 1040));
    assert(peer.network_stats().path_changes == 0);
    assert(peer.receive_datagram(0, relay_wrap(relay, 3333, 1111, encrypted), 1040));
    assert(peer.audio_stats().received == 1 && peer.network_stats().path_changes == 1);
    peer.play(1100, heard);
    assert(std::any_of(heard.begin(), heard.end(), [](auto x) { return x != 0; }));
    // Delayed controls on the old interface must not steal the media route.
    assert(transport.send(media_state_message(false), 1100, encrypted));
    assert(peer.receive_datagram(0, relay_wrap(relay, 2222, 1111, encrypted), 1100));
    peer.capture(pcm, false, 1100);
    bool sent = false;
    while (peer.pop_datagram(d)) {
        assert(relay_unwrap(relay, 3333, d.packet, sender, payload));
        sent = true;
    }
    assert(sent && peer.network_stats().path_changes == 1);
    std::cout << "CALL PATH PASS: alternate interface STUN reply, authenticated audio migration, "
                 "corrupt packet rejection, no control-path flapping\n";
}
void early_probe_test() {
    Key key{};
    RelayEndpoint relay;
    relay.ip = "127.0.0.1";
    relay.port = 599;
    relay.server_id = 1;
    IceParameters local{"aliceUfrag", "alicePassword0123456789012", {}},
        remote{"bobsUfrag", "bobsPassword01234567890123", {}};
    CallPeer peer(key, true, {relay}, local, 1111, 123456);
    WireConnection signaling(key, false, true);
    Bytes encrypted;
    assert(peer.start(1000));
    assert(signaling.send(ice_message(remote), 1000, encrypted));
    assert(peer.receive_signaling(encrypted, 1000));
    StunTransaction tx{};
    tx[0] = 52;
    assert(peer.receive_datagram(
        0, relay_wrap(relay, 2222, 1111, stun_request(tx, remote, local, false, 987654, false)),
        1010));
    Datagram d;
    while (peer.pop_datagram(d)) {
    }
    remote.candidates = {relay_candidate({1, 3333, 599})};
    assert(signaling.send(ice_message(remote), 1020, encrypted));
    assert(peer.receive_signaling(encrypted, 1020));
    WireConnection stale_transport(key, false, false);
    assert(stale_transport.send(media_state_message(false), 1020, encrypted));
    assert(peer.receive_datagram(0, relay_wrap(relay, 2222, 1111, encrypted), 1020));
    assert(!peer.connected());
    peer.tick(1020);
    bool probed = false;
    Bytes payload;
    std::uint32_t sender = 0;
    while (peer.pop_datagram(d)) {
        if (!relay_unwrap(relay, 3333, d.packet, sender, payload) || !is_stun(payload)) continue;
        StunBinding binding;
        assert(stun_authenticate(payload, remote.password, binding));
        probed |= !binding.response;
    }
    assert(probed);
    std::cout << "CALL PATH PASS: offered candidate replaces provisional early-probe tag\n";
}
void cross_relay_consent_test(bool stale_consent, bool confirm_new_path) {
    Key key{};
    RelayEndpoint first, second;
    first.id = 7; first.server_id = 1; first.ip = "127.0.0.1"; first.port = 599;
    second = first; second.id = 8; second.server_id = 2;
    const std::array<RelayEndpoint, 2> relays{first, second};
    const std::array<std::uint32_t, 2> remote_tags{2222, 3333};
    IceParameters local{"aliceUfrag", "alicePassword0123456789012", {}},
        remote{"bobsUfrag", "bobsPassword01234567890123",
               {relay_candidate({1, 2222, 599}), relay_candidate({2, 3333, 599})}};
    CallPeer peer(key, true, {first, second}, local, 1111, 123456);
    WireConnection signal(key, false, true), transport(key, false, false);
    Bytes encrypted, payload;
    std::uint32_t sender = 0;
    assert(peer.start(1000));
    assert(signal.send(ice_message(remote), 1000, encrypted));
    assert(peer.receive_signaling(encrypted, 1000));
    peer.tick(1000);
    const auto answer = [&](const Datagram& d, std::uint64_t now) {
        if (!relay_unwrap(relays[d.relay], remote_tags[d.relay], d.packet, sender, payload) ||
            !is_stun(payload)) return false;
        StunBinding binding;
        assert(stun_authenticate(payload, remote.password, binding));
        if (binding.response) return false;
        assert(peer.receive_datagram(
            d.relay, relay_wrap(relays[d.relay], remote_tags[d.relay], 1111,
                stun_response(binding.transaction, remote.password, 0x7f000001, 599)), now));
        return true;
    };
    Datagram d;
    bool primary_checked = false, secondary_checked = false;
    while (peer.pop_datagram(d)) {
        if (d.relay == 0) primary_checked |= answer(d, 1010);
        else if (stale_consent) secondary_checked |= answer(d, 1010);
    }
    assert(primary_checked && secondary_checked == stale_consent);
    assert(transport.send(media_state_message(false), 1020, encrypted));
    assert(peer.receive_datagram(0, relay_wrap(first, 2222, 1111, encrypted), 1020));
    assert(peer.connected() && peer.selected_relay_id() == first.id);
    // Keep only the established path alive until the other path's initial
    // consent, if any, is stale. This also covers never-confirmed reflectors.
    peer.tick(14000);
    primary_checked = false;
    while (peer.pop_datagram(d)) if (d.relay == 0) primary_checked |= answer(d, 14010);
    assert(primary_checked && peer.error().empty());
    CallAudio remote_audio(false);
    AudioFrame pcm{};
    pcm.fill(1200);
    const auto send_audio = [&](std::uint64_t now) {
        Bytes rtp;
        assert(remote_audio.encode(pcm, false, rtp));
        assert(transport.send(audio_message(rtp), now, encrypted));
        assert(peer.receive_datagram(1, relay_wrap(second, 3333, 1111, encrypted), now));
    };
    send_audio(20000);
    assert(peer.selected_relay_id() == second.id && peer.audio_stats().received == 1);
    peer.tick(20000);
    assert(peer.connected() && peer.error().empty());
    bool new_check = false;
    while (peer.pop_datagram(d)) {
        if (d.relay != 1 ||
            !relay_unwrap(second, 3333, d.packet, sender, payload) || !is_stun(payload)) continue;
        new_check = true;
        if (confirm_new_path) assert(answer(d, 25000));
    }
    assert(new_check);
    // Neither fresh RTP on the same path nor a corrupted alternate packet
    // can keep an unconfirmed path alive beyond its consent window.
    send_audio(30000);
    auto damaged = encrypted;
    damaged.back() ^= 1;
    assert(!peer.receive_datagram(0, relay_wrap(first, 4444, 1111, damaged), 34000));
    peer.tick(35001);
    if (confirm_new_path) {
        assert(peer.connected() && peer.error().empty());
        peer.tick(40001);
    }
    assert(!peer.connected() && peer.error() == "Call connection lost");
    std::cout << "CALL PATH PASS: cross-relay migration, "
              << (stale_consent ? "stale" : "absent") << " consent, "
              << (confirm_new_path ? "STUN renewal" : "bounded grace timeout") << "\n";
}
int main() {
    alternate_path_test();
    early_probe_test();
    for (bool stale : {false, true})
        for (bool confirm : {false, true}) cross_relay_consent_test(stale, confirm);
    Key key{};
    for (unsigned i = 0; i < 256; ++i) key[i] = i;
    RelayEndpoint relay;
    relay.id = 7;
    relay.server_id = 1;
    relay.ip = "127.0.0.1";
    relay.port = 599;
    for (unsigned i = 0; i < 16; ++i) relay.tag[i] = i + 1;
    IceParameters alice{"aliceUfrag", "alicePassword0123456789012", {}},
        bob{"bobsUfrag", "bobsPassword01234567890123", {}};
    CallPeer a(key, true, {relay}, alice, 1111, 123456789),
        b(key, false, {relay}, bob, 2222, 987654321);
    assert(a.start(1000) && b.start(1000));
    Socket sa, sb, reflector;
    Bytes bytes;
    AudioFrame pcm{}, pa{}, pb{};
    unsigned delivered = 0, dropped = 0;
    long long energy_a = 0, energy_b = 0;
    for (unsigned frame = 0; frame < 1500; ++frame) {
        const auto now = 1000 + frame * 20;
        a.tick(now);
        b.tick(now);
        while (a.pop_signaling(bytes)) assert(b.receive_signaling(bytes, now));
        while (b.pop_signaling(bytes)) assert(a.receive_signaling(bytes, now));
        for (unsigned j = 0; j < pcm.size(); ++j)
            pcm[j] = static_cast<std::int16_t>(9000 * std::sin((frame * 320 + j) * 0.08639));
        a.capture(pcm, frame >= 600 && frame < 800, now);
        b.capture(pcm, false, now);
        for (int rounds = 0; rounds < 5; ++rounds) {
            Datagram d;
            while (a.pop_datagram(d)) sa.send(reflector.address, d.packet);
            while (b.pop_datagram(d)) sb.send(reflector.address, d.packet);
            while (reflector.receive(bytes)) {
                if (bytes.size() == 40 && bytes[16] == 255) continue;
                if (bytes.size() < 24) continue;
                const unsigned tag = bytes[12] | unsigned(bytes[13]) << 8 |
                                     unsigned(bytes[14]) << 16 | unsigned(bytes[15]) << 24;
                // Deterministic 7% media-path loss, including ICE and reliable controls.
                if (++delivered % 14 == 0 || (frame >= 400 && frame < 403)) {
                    ++dropped;
                    continue;
                }
                assert(tag == 1111 || tag == 2222);
                reflector.send(tag == 1111 ? sa.address : sb.address, bytes);
            }
            while (sa.receive(bytes)) (void)a.receive_datagram(0, bytes, now);
            while (sb.receive(bytes)) (void)b.receive_datagram(0, bytes, now);
        }
        a.play(now, pa);
        b.play(now, pb);
        if (frame > 100 && frame < 500)
            for (unsigned j = 0; j < pa.size(); ++j) {
                energy_a += std::abs(pa[j]);
                energy_b += std::abs(pb[j]);
            }
        if (!a.error().empty() || !b.error().empty())
            std::cerr << "frame=" << frame << " caller=" << a.error() << " callee=" << b.error()
                      << "\n";
        assert(a.error().empty() && b.error().empty());
    }
    assert(a.connected() && b.connected() && a.selected_relay_id() == 7 &&
           b.selected_relay_id() == 7);
    assert(energy_a > 10000000 && energy_b > 10000000);
    assert(dropped > 100);
    assert(a.audio_stats().concealed > 0 && b.audio_stats().concealed > 0);
    // 120ms packets sent by the current WebRTC engine decode into six 20ms slices.
    int err = 0;
    auto* encoder = opus_encoder_create(48000, 2, OPUS_APPLICATION_VOIP, &err);
    assert(encoder && err == OPUS_OK);
    CallAudio receiver(false);
    std::vector<opus_int16> long_pcm(5760 * 2, 1000);
    std::array<unsigned char, 1275> opus{};
    const int n = opus_encode(encoder, long_pcm.data(), 5760, opus.data(), opus.size());
    assert(n > 0);
    opus_encoder_destroy(encoder);
    Bytes rtp{0x80, 111, 0, 1, 0, 0, 0, 0, 0, 0, 0, 2};
    rtp.insert(rtp.end(), opus.begin(), opus.begin() + n);
    assert(receiver.receive(rtp, 1000));
    for (unsigned i = 0; i < 6; ++i) receiver.play(1060 + i * 20, pa);
    assert(receiver.stats().concealed == 0);
    // Mute/pause does not permanently reject a resumed RTP sequence.
    assert(receiver.receive(rtp, 3000));
    receiver.play(3060, pa);
    const auto as = a.audio_stats(), bs = b.audio_stats();
    std::cout << "CALL PEER UDP PASS: 30s bidirectional encrypted Opus, actual localhost "
                 "sockets/reflector, "
              << dropped << " dropped packets; received=" << as.received << "/" << bs.received
              << ", concealment=" << as.concealed << "/" << bs.concealed
              << "; 120ms stereo peer decode and mute/resume\n";
}
