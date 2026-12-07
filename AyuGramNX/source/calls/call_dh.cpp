#include <algorithm>
#include <cstring>

#include "tg3ds/calls/dh.hpp"
#include "tg3ds/calls/known_dh_prime.hpp"
#include "tg3ds/platform/network.hpp"
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
#include <mbedtls/bignum.h>
#else
#include <openssl/bn.h>
#endif

namespace tg3ds::calls {
namespace {
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
struct Big {
    mbedtls_mpi n;
    Big() { mbedtls_mpi_init(&n); }
    ~Big() { mbedtls_mpi_free(&n); }
};
bool read(Big& n, const std::uint8_t* p, std::size_t size) {
    return mbedtls_mpi_read_binary(&n.n, p, size) == 0;
}
bool small(Big& n, int v) { return mbedtls_mpi_lset(&n.n, v) == 0; }
bool sub(Big& n, const Big& a, const Big& b) { return mbedtls_mpi_sub_mpi(&n.n, &a.n, &b.n) == 0; }
bool shift_left(Big& n, unsigned bits) { return mbedtls_mpi_shift_l(&n.n, bits) == 0; }
bool shift_right(Big& n, unsigned bits) { return mbedtls_mpi_shift_r(&n.n, bits) == 0; }
bool power(Big& n, const Big& a, const Big& b, const Big& p) {
    return mbedtls_mpi_exp_mod(&n.n, &a.n, &b.n, &p.n, nullptr) == 0;
}
int compare(const Big& a, const Big& b) { return mbedtls_mpi_cmp_mpi(&a.n, &b.n); }
bool write(const Big& n, std::uint8_t* p, std::size_t size) {
    return mbedtls_mpi_write_binary(&n.n, p, size) == 0;
}
int random_bytes(void*, unsigned char* p, std::size_t n) {
    return platform::secure_random(p, n) ? 0 : -1;
}
bool prime(const Big& n) { return mbedtls_mpi_is_prime_ext(&n.n, 32, random_bytes, nullptr) == 0; }
unsigned mod(const Big& n, unsigned x) {
    mbedtls_mpi_uint v = 0;
    return mbedtls_mpi_mod_int(&v, &n.n, x) == 0 ? static_cast<unsigned>(v) : UINT32_MAX;
}
#else
struct Big {
    BIGNUM* n = BN_new();
    ~Big() { BN_clear_free(n); }
};
struct Context {
    BN_CTX* p = BN_CTX_new();
    ~Context() { BN_CTX_free(p); }
};
bool read(Big& n, const std::uint8_t* p, std::size_t size) {
    return n.n && BN_bin2bn(p, static_cast<int>(size), n.n);
}
bool small(Big& n, int v) { return n.n && BN_set_word(n.n, v) == 1; }
bool sub(Big& n, const Big& a, const Big& b) {
    return n.n && a.n && b.n && BN_sub(n.n, a.n, b.n) == 1;
}
bool shift_left(Big& n, unsigned bits) { return n.n && BN_lshift(n.n, n.n, bits) == 1; }
bool shift_right(Big& n, unsigned bits) { return n.n && BN_rshift(n.n, n.n, bits) == 1; }
bool power(Big& n, const Big& a, const Big& b, const Big& p) {
    Context c;
    return c.p && n.n && a.n && b.n && p.n &&
           BN_mod_exp_mont_consttime(n.n, a.n, b.n, p.n, c.p, nullptr) == 1;
}
int compare(const Big& a, const Big& b) { return BN_cmp(a.n, b.n); }
bool write(const Big& n, std::uint8_t* p, std::size_t size) {
    return n.n && BN_bn2binpad(n.n, p, static_cast<int>(size)) == static_cast<int>(size);
}
bool prime(const Big& n) {
    Context c;
    return n.n && c.p && BN_check_prime(n.n, c.p, nullptr) == 1;
}
unsigned mod(const Big& n, unsigned x) {
    return n.n ? static_cast<unsigned>(BN_mod_word(n.n, x)) : UINT32_MAX;
}
#endif
bool safe_value(const Big& value, const Big& p) {
    Big lower, upper;
    return small(lower, 1) && shift_left(lower, 1984) && sub(upper, p, lower) &&
           compare(value, lower) >= 0 && compare(value, upper) <= 0;
}
bool generator_matches(int g, const Big& p) {
    switch (g) {
        case 2:
            return mod(p, 8) == 7;
        case 3:
            return mod(p, 3) == 2;
        case 4:
            return true;
        case 5:
            return mod(p, 5) == 1 || mod(p, 5) == 4;
        case 6:
            return mod(p, 24) == 19 || mod(p, 24) == 23;
        case 7:
            return mod(p, 7) == 3 || mod(p, 7) == 5 || mod(p, 7) == 6;
        default:
            return false;
    }
}
}  // namespace
DhExchange::~DhExchange() { erase_secret(exponent_.data(), exponent_.size()); }
bool DhExchange::generate(int generator, const Bytes& bytes, const Bytes& server_random,
                          std::string& error) {
    prime_.clear();
    public_.clear();
    erase_secret(exponent_.data(), exponent_.size());
    if (bytes.size() != 256 || !(bytes.front() & 0x80) || !(bytes.back() & 1) ||
        server_random.size() != 256) {
        error = "Invalid call DH parameters";
        return false;
    }
    Big p, q, one, g;
    if (!read(p, bytes.data(), bytes.size()) || !small(one, 1) || !sub(q, p, one) ||
        !shift_right(q, 1) || !generator_matches(generator, p) ||
        (!(std::equal(bytes.begin(), bytes.end(), kTelegramDhPrime.begin())) &&
         (!prime(p) || !prime(q))) ||
        !small(g, generator)) {
        error = "Unsafe call DH group";
        return false;
    }
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        if (!platform::secure_random(exponent_.data(), exponent_.size())) {
            error = "Call random source unavailable";
            return false;
        }
        for (std::size_t i = 0; i < exponent_.size(); ++i) exponent_[i] ^= server_random[i];
        Big exponent, value;
        if (!read(exponent, exponent_.data(), exponent_.size()) || !power(value, g, exponent, p))
            break;
        if (!safe_value(value, p)) continue;
        Bytes pub(256);
        if (!write(value, pub.data(), pub.size())) break;
        prime_ = bytes;
        public_ = std::move(pub);
        return true;
    }
    erase_secret(exponent_.data(), exponent_.size());
    error = "Call key generation failed";
    return false;
}
mtproto::Sha256Digest DhExchange::commitment() const {
    mtproto::Sha256Digest hash{};
    if (!public_.empty()) mtproto::sha256_digest(public_.data(), public_.size(), hash);
    return hash;
}
bool DhExchange::finish(const Bytes& peer, Key& key, std::int64_t& fingerprint,
                        std::string& error) const {
    erase_secret(key.data(), key.size());
    fingerprint = 0;
    if (prime_.size() != 256 || public_.empty() || peer.empty() || peer.size() > 256) {
        error = "Missing call key exchange";
        return false;
    }
    Big p, g, exponent, value;
    if (!read(p, prime_.data(), prime_.size()) || !read(g, peer.data(), peer.size()) ||
        !safe_value(g, p) || !read(exponent, exponent_.data(), exponent_.size()) ||
        !power(value, g, exponent, p) || !write(value, key.data(), key.size()) ||
        !call_fingerprint(key, fingerprint)) {
        erase_secret(key.data(), key.size());
        error = "Unsafe call public key";
        return false;
    }
    return true;
}
bool call_fingerprint(const Key& key, std::int64_t& fingerprint) {
    mtproto::Sha1Digest hash{};
    if (!mtproto::sha1_digest(key.data(), key.size(), hash)) return false;
    std::uint64_t bits = 0;
    for (unsigned i = 0; i < 8; ++i) bits |= std::uint64_t(hash[12 + i]) << (8 * i);
    std::memcpy(&fingerprint, &bits, sizeof(bits));
    erase_secret(hash.data(), hash.size());
    return true;
}
bool call_verification(const Key& key, const Bytes& caller_public, mtproto::Sha256Digest& result) {
    if (caller_public.empty() || caller_public.size() > 256) return false;
    Bytes joined(key.begin(), key.end());
    joined.insert(joined.end(), caller_public.begin(), caller_public.end());
    const bool ok = mtproto::sha256_digest(joined.data(), joined.size(), result);
    erase_secret(joined.data(), joined.size());
    return ok;
}
}  // namespace tg3ds::calls
