#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>

#include <algorithm>
#include <cassert>
#include <iostream>
#include <random>

#include "tg3ds/calls/relay.hpp"
#include "tg3ds/calls/wire.hpp"
using namespace tg3ds::calls;
static Bytes reference(const Key& key, bool caller, bool signaling, const Bytes& plain) {
    const unsigned x = (caller ? 0 : 8) + (signaling ? 128 : 0);
    Bytes data(key.begin() + 88 + x, key.begin() + 120 + x);
    data.insert(data.end(), plain.begin(), plain.end());
    unsigned char digest[32], a[32], b[32], aes[32], iv[16];
    SHA256(data.data(), data.size(), digest);
    data.assign(digest + 8, digest + 24);
    data.insert(data.end(), key.begin() + x, key.begin() + x + 36);
    SHA256(data.data(), data.size(), a);
    data.assign(key.begin() + 40 + x, key.begin() + 76 + x);
    data.insert(data.end(), digest + 8, digest + 24);
    SHA256(data.data(), data.size(), b);
    std::copy_n(a, 8, aes);
    std::copy_n(b + 8, 16, aes + 8);
    std::copy_n(a + 24, 8, aes + 24);
    std::copy_n(b, 4, iv);
    std::copy_n(a + 8, 8, iv + 4);
    std::copy_n(b + 24, 4, iv + 12);
    Bytes out(plain.size() + 32);
    std::copy_n(digest + 8, 16, out.data());
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    assert(ctx);
    int n = 0, m = 0;
    assert(EVP_EncryptInit_ex(ctx, EVP_aes_256_ctr(), nullptr, aes, iv) == 1);
    assert(EVP_EncryptUpdate(ctx, out.data() + 16, &n, plain.data(),
                             static_cast<int>(plain.size())) == 1);
    assert(EVP_EncryptFinal_ex(ctx, out.data() + 16 + n, &m) == 1);
    EVP_CIPHER_CTX_free(ctx);
    out.resize(16 + n + m);
    return out;
}
static Bytes hex(const char* text) {
    Bytes b;
    unsigned n = 0;
    int count = 0;
    for (; *text; ++text) {
        char c = *text;
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) continue;
        n = n * 16 + v;
        if (++count == 2) {
            b.push_back(n);
            n = 0;
            count = 0;
        }
    }
    assert(!count);
    return b;
}
int main() {
    Key key{};
    for (unsigned i = 0; i < key.size(); ++i) key[i] = static_cast<unsigned char>(i);
    for (bool signal : {false, true})
        for (bool caller : {false, true}) {
            PacketCipher send(key, caller, signal), receive(key, !caller, signal),
                wrong_direction(key, caller, signal), wrong_channel(key, !caller, !signal);
            for (std::size_t size : {5, 21, 960, 1436, 16368}) {
                Bytes p(size);
                for (std::size_t i = 0; i < size; ++i)
                    p[i] = static_cast<unsigned char>(i * 17 + 11);
                Bytes c, d;
                assert(send.seal(p, c));
                assert(c == reference(key, caller, signal, p));
                assert(receive.open(c, d) && d == p);
                assert(!wrong_direction.open(c, d) && d.empty());
                assert(!wrong_channel.open(c, d));
                for (std::size_t i = 0; i < c.size();
                     i += std::max<std::size_t>(1, c.size() / 20)) {
                    c[i] ^= 1;
                    assert(!receive.open(c, d) && d.empty());
                    c[i] ^= 1;
                }
                assert(!receive.open(Bytes(c.begin(), c.end() - 1), d));
            }
        }
    ReplayWindow replay;
    assert(!replay.accept(0));
    assert(replay.accept(100));
    assert(replay.accept(37));
    assert(!replay.accept(36));
    assert(!replay.accept(100));
    assert(replay.accept(200));
    assert(!replay.accept(100));
    assert(!replay.accept(1U << 30));
    for (bool signal : {false, true}) {
        WireConnection a(key, true, signal), b(key, false, signal);
        Bytes p, q;
        std::vector<WireMessage> messages;
        IceParameters ice{"abcd", "123456789012345678901234", {relay_candidate({1, 123, 599})}};
        assert(a.send(ice_message(ice), 100, p));
        assert(b.receive(p, messages) && messages.size() == 1);
        IceParameters decoded;
        assert(read_ice_message(messages[0], decoded) && decoded.candidates == ice.candidates);
        assert(!b.receive(p, messages));
        // Drop ack; sender retries in a NEW outer packet, receiver acks without redelivery.
        assert(b.service(101, q));
        assert(a.service(1000, p));
        assert(b.receive(p, messages) && messages.empty());
        assert(b.service(1001, q));
        assert(a.receive(q, messages) && a.pending_count() == 0);
        assert(!a.service(2000, p));
        // Two pending reliable messages must be delivered in order, even if the first packet was
        // lost.
        assert(a.send(media_state_message(true), 2001, p));
        assert(a.send(media_state_message(false), 2002, p));
        assert(b.receive(p, messages) && messages.size() == 2 && messages[0].body[0] == 0 &&
               messages[1].body[0] == 1);
        assert(b.service(2003, q));
        assert(a.receive(q, messages) && a.pending_count() == 0);
        assert(a.send(audio_message({0x80, 111, 0, 2}), 2004, p));
        assert(b.receive(p, messages) && messages.size() == 1 &&
               messages[0].body == Bytes({0x80, 111, 0, 2}));
        assert(a.send(audio_only_formats_message(), 2005, p));
        assert(a.send(audio_message({8, 7, 6}), 2006, q));
        assert(b.receive(q, messages) && messages.size() == 1 && messages[0].type == 5);
        assert(b.receive(p, messages) && messages.size() == 1 && messages[0].type == 2);
        // Malformed authenticated payload does not consume the receive counter.
        PacketCipher sender(key, true, signal);
        Bytes bad, good;
        assert(sender.seal({0x80, 0, 0, 100, 123}, bad));
        assert(!b.receive(bad, messages));
        assert(sender.seal({0x80, 0, 0, 100, 5, 1}, good));
        assert(b.receive(good, messages));
    }
    RelayEndpoint relay;
    relay.port = 599;
    relay.server_id = 3;
    for (unsigned i = 0; i < 16; ++i) relay.tag[i] = i;
    const auto candidate = relay_candidate({3, 0xf0001234, 599});
    RelayCandidate parsed;
    assert(parse_relay_candidate(candidate, parsed) && parsed.tag == 0xf0001234);
    for (const auto& bad : {"candidate:1 1 udp 4 reflector-3-4294967296.reflector 599 typ relay",
                            "candidate:1 1 udp 4 reflector-3-0.reflector 599 typ relay",
                            "candidate:1 1 udp 4 reflector-3-123.reflector 0 typ relay"})
        assert(!parse_relay_candidate(bad, parsed));
    auto packet = relay_wrap(relay, 123, 456, {1, 2, 3, 4, 5});
    Bytes payload;
    std::uint32_t sender = 0;
    assert(relay_unwrap(relay, 456, packet, sender, payload) && sender == 123 &&
           payload == Bytes({1, 2, 3, 4, 5}));
    assert(!relay_unwrap(relay, 123, packet, sender, payload));
    packet[20] = 0xff;
    assert(!relay_unwrap(relay, 456, packet, sender, payload));
    assert(relay_hello(relay, 123).size() == 40);
    IceParameters local{"loca", "localPASSWORD123456789012", {}},
        remote{"remo", "remotePASSWORD12345678901", {}};
    StunTransaction transaction{};
    transaction[0] = 15;
    StunBinding binding;
    auto request = stun_request(transaction, local, remote, true, 0x1234567812345678, true);
    assert(stun_authenticate(request, remote.password, binding) && binding.nominate &&
           binding.controlling && binding.transaction == transaction &&
           binding.username == "remo:loca");
    assert(!stun_authenticate(request, local.password, binding));
    auto response = stun_response(transaction, remote.password, 0x7f000001, 599);
    assert(stun_authenticate(response, remote.password, binding) && binding.response);
    for (std::size_t i = 0; i < request.size(); ++i) {
        request[i] ^= 1;
        assert(!stun_authenticate(request, remote.password, binding));
        request[i] ^= 1;
    }
    // RFC 5769 section 2.1, independently published short-term HMAC + CRC vector.
    const auto rfc =
        hex("000100582112a442b7e7a701bc34d686fa87dfae802200105354554e207465737420636c69656e74002400"
            "046e0001ff80290008932ff9b151263b36000600096576746a3a68367659202020000800149aeaa70cbfd8"
            "cb56781ef2b5b2d3f249c1b571a280280004e57a3bcf");
    assert(stun_authenticate(rfc, "VOkJxbRl1RmTxUk/WvJxBt", binding));
    assert(binding.username == "evtj:h6vY");
    std::mt19937 rng(17);
    PacketCipher encrypt(key, true, true);
    WireConnection fuzz(key, false, true);
    for (unsigned i = 0; i < 10000; ++i) {
        Bytes p(5 + rng() % 300);
        for (auto& byte : p) byte = static_cast<std::uint8_t>(rng());
        Bytes encrypted;
        assert(encrypt.seal(p, encrypted));
        std::vector<WireMessage> m;
        (void)fuzz.receive(encrypted, m);
    }
    std::cout
        << "CALL WIRE PASS: OpenSSL cross-check, direction/channel separation, corruption, replay, "
           "loss/retry/order, relay bounds, RFC5769, 10000 malformed authenticated packets\n";
}
