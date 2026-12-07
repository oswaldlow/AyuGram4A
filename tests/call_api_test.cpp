#include <openssl/bn.h>

#include <cassert>
#include <iostream>

#include "call_test_gzip.hpp"
#include "tg3ds/calls/api.hpp"
#include "tg3ds/calls/dh.hpp"
#include "tg3ds/calls/known_dh_prime.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_schema_table.hpp"
using namespace tg3ds::calls;
using tg3ds::mtproto::TlWriter;
void proto(TlWriter& w) {
    w.put_u32(0xfc878fc8);
    w.put_u32(2);
    w.put_i32(65);
    w.put_i32(92);
    w.put_u32(0x1cb5c415);
    w.put_i32(1);
    w.put_string("2.7.7");
}
void requested(TlWriter& w) {
    w.put_u32(0x14b0ed0c);
    w.put_u32(0);
    w.put_i64(123);
    w.put_i64(456);
    w.put_i32(100);
    w.put_i64(11);
    w.put_i64(22);
    w.put_bytes(Bytes(32, 7));
    proto(w);
}
int main() {
    Bytes p(kTelegramDhPrime.begin(), kTelegramDhPrime.end()), random(256, 5);
    std::string error;
    // Check the fast-path pinned group with independent big-number primality tests.
    BIGNUM* bn = BN_bin2bn(p.data(), p.size(), nullptr);
    BN_CTX* ctx = BN_CTX_new();
    assert(bn && ctx && BN_check_prime(bn, ctx, nullptr) == 1);
    assert(BN_sub_word(bn, 1) == 1 && BN_rshift1(bn, bn) == 1 &&
           BN_check_prime(bn, ctx, nullptr) == 1);
    BN_free(bn);
    BN_CTX_free(ctx);
    DhExchange a, b;
    assert(a.generate(3, p, random, error));
    assert(b.generate(3, p, random, error));
    assert(a.public_value() != b.public_value());
    Key ka{}, kb{};
    std::int64_t fa = 0, fb = 0;
    assert(a.finish(b.public_value(), ka, fa, error) && b.finish(a.public_value(), kb, fb, error));
    assert(ka == kb && fa == fb);
    tg3ds::mtproto::Sha256Digest va{}, vb{};
    assert(call_verification(ka, a.public_value(), va) &&
           call_verification(kb, a.public_value(), vb) && va == vb);
    for (const Bytes& bad : {Bytes{}, Bytes{0}, Bytes{1}, p, Bytes(257, 1)}) {
        Key key = ka;
        assert(!a.finish(bad, key, fb, error) && key == Key{});
    }
    DhExchange bad;
    assert(!bad.generate(1, p, random, error));
    assert(!bad.generate(3, p, Bytes(255), error));
    auto composite = p;
    composite.back() &= 0xfe;
    assert(!bad.generate(3, composite, random, error));
    TlWriter dh;
    dh.put_u32(0x2c221edd);
    dh.put_i32(3);
    dh.put_bytes(p);
    dh.put_i32(4);
    dh.put_bytes(random);
    DhConfig config;
    assert(parse_dh_config(dh.data(), config) && config.generator == 3 && config.prime == p);
    PhoneUpdates updates;
    TlWriter box;
    box.put_u32(0xec82e140);
    requested(box);
    box.put_u32(0x1cb5c415);
    box.put_i32(2);
    for (auto id : {11, 22}) {
        box.put_u32(tg3ds::mtproto::tl_schema::ctor::user);
        box.put_u32(2);
        box.put_u32(0);
        box.put_i64(id);
        box.put_string("Synthetic call counterpart");
    }
    assert(parse_phone_updates(box.data(), updates) && updates.calls.size() == 1 &&
           updates.calls[0].id == 123 && updates.calls[0].supports_audio());
    assert(updates.calls[0].public_value == Bytes(32, 7));
    assert(parse_phone_updates(call_test_gzip(box.data()), updates) && updates.calls.size() == 1);
    assert(parse_dh_config(call_test_gzip(dh.data()), config) && config.prime == p);
    auto corrupt = call_test_gzip(box.data());
    tg3ds::mtproto::TlReader wrapper(corrupt);
    std::uint32_t wrapped_ctor = 0;
    Bytes compressed;
    assert(wrapper.get_u32(wrapped_ctor) && wrapper.get_bytes(compressed));
    compressed[compressed.size() - 8] ^= 1;  // corrupt gzip CRC, not an ignored header field
    TlWriter broken;
    broken.put_u32(0x3072cfa1);
    broken.put_bytes(compressed);
    corrupt = broken.take();
    assert(!parse_phone_updates(corrupt, updates));
    assert(!parse_phone_updates(call_test_gzip(Bytes(300000, 0)), updates));

    for (std::size_t i = 0; i < box.data().size(); ++i)
        assert(!parse_phone_updates(Bytes(box.data().begin(), box.data().begin() + i), updates));
    TlWriter push;
    push.put_u32(0x78d4dec1);  // updateShort
    push.put_u32(tg3ds::mtproto::tl_schema::ctor::updatePhoneCall);
    requested(push);
    push.put_i32(101);
    assert(parse_phone_updates(push.data(), updates) && updates.calls.size() == 1);
    TlWriter signal;
    signal.put_u32(0x78d4dec1);
    signal.put_u32(tg3ds::mtproto::tl_schema::ctor::updatePhoneCallSignalingData);
    signal.put_i64(123);
    signal.put_bytes({1, 2, 3});
    signal.put_i32(101);
    assert(parse_phone_updates(signal.data(), updates) && updates.signals.size() == 1 &&
           updates.signals[0].data == Bytes({1, 2, 3}));
    assert(parse_phone_updates(call_test_gzip(signal.data()), updates) &&
           updates.signals.size() == 1);
    std::cout << "CALL API/DH PASS: pinned safe prime independently checked, symmetric DH, unsafe "
                 "values erased/rejected, fingerprint, complete/truncated TL and signaling\n";
}
