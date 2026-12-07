#include <algorithm>
#include <cstring>

#include "tg3ds/calls/crypto.hpp"
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
#include <mbedtls/aes.h>
#include <mbedtls/md.h>
#else
#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonHMAC.h>
#endif

namespace tg3ds::calls {
namespace {
constexpr std::size_t kPacketLimit = 16 * 1024;
bool hash_join(const std::uint8_t* a, std::size_t na, const std::uint8_t* b, std::size_t nb,
               mtproto::Sha256Digest& out) {
    if (na > kPacketLimit || nb > kPacketLimit) return false;
    Bytes joined;
    joined.reserve(na + nb);
    joined.insert(joined.end(), a, a + na);
    joined.insert(joined.end(), b, b + nb);
    const bool ok = mtproto::sha256_digest(joined.data(), joined.size(), out);
    erase_secret(joined.data(), joined.size());
    return ok;
}
bool crypt(const Key& secret, unsigned x, const std::uint8_t* msg_key, const std::uint8_t* data,
           std::size_t size, std::uint8_t* out) {
    mtproto::Sha256Digest a{}, b{};
    std::array<std::uint8_t, 32> key{};
    std::array<std::uint8_t, 16> iv{};
    bool ok = hash_join(msg_key, 16, secret.data() + x, 36, a) &&
              hash_join(secret.data() + 40 + x, 36, msg_key, 16, b);
    if (ok) {
        std::copy_n(a.data(), 8, key.data());
        std::copy_n(b.data() + 8, 16, key.data() + 8);
        std::copy_n(a.data() + 24, 8, key.data() + 24);
        // tgcalls CryptoHelper::PrepareAesKeyIv, the first 16 bytes of
        // the MTProto 2.0 IV: b[0:4] + a[8:16] + b[24:28].
        std::copy_n(b.data(), 4, iv.data());
        std::copy_n(a.data() + 8, 8, iv.data() + 4);
        std::copy_n(b.data() + 24, 4, iv.data() + 12);
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
        mbedtls_aes_context ctx;
        mbedtls_aes_init(&ctx);
        std::array<std::uint8_t, 16> stream{};
        std::size_t offset = 0;
        ok = mbedtls_aes_setkey_enc(&ctx, key.data(), 256) == 0 &&
             mbedtls_aes_crypt_ctr(&ctx, size, &offset, iv.data(), stream.data(), data, out) == 0;
        mbedtls_aes_free(&ctx);
        erase_secret(stream.data(), stream.size());
#else
        CCCryptorRef ctx = nullptr;
        std::size_t written = 0;
        ok = CCCryptorCreateWithMode(kCCEncrypt, kCCModeCTR, kCCAlgorithmAES, ccNoPadding,
                                     iv.data(), key.data(), key.size(), nullptr, 0, 0,
                                     kCCModeOptionCTR_BE, &ctx) == kCCSuccess;
        if (ok)
            ok = CCCryptorUpdate(ctx, data, size, out, size, &written) == kCCSuccess &&
                 written == size;
        if (ctx) CCCryptorRelease(ctx);
#endif
    }
    erase_secret(a.data(), a.size());
    erase_secret(b.data(), b.size());
    erase_secret(key.data(), key.size());
    erase_secret(iv.data(), iv.size());
    return ok;
}
}  // namespace
void erase_secret(void* data, std::size_t size) {
    auto p = static_cast<volatile std::uint8_t*>(data);
    while (size--) *p++ = 0;
}
bool constant_equal(const void* a, const void* b, std::size_t size) {
    const auto* x = static_cast<const std::uint8_t*>(a);
    const auto* y = static_cast<const std::uint8_t*>(b);
    volatile unsigned difference = 0;
    for (std::size_t i = 0; i < size; ++i) difference |= x[i] ^ y[i];
    return difference == 0;
}
bool hmac_sha1(const std::uint8_t* key, std::size_t key_size, const std::uint8_t* data,
               std::size_t size, mtproto::Sha1Digest& result) {
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    const auto* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    return info && mbedtls_md_hmac(info, key, key_size, data, size, result.data()) == 0;
#else
    CCHmac(kCCHmacAlgSHA1, key, key_size, data, size, result.data());
    return true;
#endif
}
PacketCipher::PacketCipher(const Key& key, bool caller, bool signaling) : key_(key) {
    send_offset_ = (caller ? 0 : 8) + (signaling ? 128 : 0);
    receive_offset_ = (caller ? 8 : 0) + (signaling ? 128 : 0);
}
PacketCipher::~PacketCipher() { erase_secret(key_.data(), key_.size()); }
bool PacketCipher::seal(const Bytes& plain, Bytes& cipher) const {
    cipher.clear();
    if (plain.size() < 5 || plain.size() > kPacketLimit - 16) return false;
    mtproto::Sha256Digest digest{};
    if (!hash_join(key_.data() + 88 + send_offset_, 32, plain.data(), plain.size(), digest))
        return false;
    cipher.resize(16 + plain.size());
    std::copy_n(digest.data() + 8, 16, cipher.data());
    const bool ok =
        crypt(key_, send_offset_, cipher.data(), plain.data(), plain.size(), cipher.data() + 16);
    erase_secret(digest.data(), digest.size());
    if (!ok) cipher.clear();
    return ok;
}
bool PacketCipher::open(const Bytes& cipher, Bytes& plain) const {
    erase_secret(plain.data(), plain.size());
    plain.clear();
    if (cipher.size() < 21 || cipher.size() > kPacketLimit) return false;
    Bytes candidate(cipher.size() - 16);
    mtproto::Sha256Digest digest{};
    const bool ok = crypt(key_, receive_offset_, cipher.data(), cipher.data() + 16,
                          candidate.size(), candidate.data()) &&
                    hash_join(key_.data() + 88 + receive_offset_, 32, candidate.data(),
                              candidate.size(), digest) &&
                    constant_equal(digest.data() + 8, cipher.data(), 16);
    erase_secret(digest.data(), digest.size());
    if (ok) plain.swap(candidate);
    erase_secret(candidate.data(), candidate.size());
    return ok;
}
bool ReplayWindow::contains_or_old(std::uint32_t counter) const {
    if (!counter || counter >= (1U << 30)) return true;
    if (counter > highest_) return false;
    const auto distance = highest_ - counter;
    return distance >= 64 || (bits_ & (std::uint64_t(1) << distance));
}
bool ReplayWindow::accept(std::uint32_t counter) {
    if (contains_or_old(counter)) return false;
    if (counter > highest_) {
        const auto distance = counter - highest_;
        bits_ = distance >= 64 ? 1 : ((bits_ << distance) | 1);
        highest_ = counter;
    } else
        bits_ |= std::uint64_t(1) << (highest_ - counter);
    return true;
}
}  // namespace tg3ds::calls
