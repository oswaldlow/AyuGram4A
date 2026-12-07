#include "tg3ds/mtproto/crypto.hpp"

#include <algorithm>
#include <array>
#include <vector>

#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
#include <mbedtls/aes.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha256.h>
#else
#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonDigest.h>
#endif

namespace tg3ds::mtproto {
namespace {

using Sha256 = Sha256Digest;

Sha256 sha256_join(const std::uint8_t* first, std::size_t first_size,
                   const std::uint8_t* second, std::size_t second_size) {
    Sha256 digest{};
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    if (mbedtls_sha256_starts_ret(&context, 0) != 0 ||
        mbedtls_sha256_update_ret(&context, first, first_size) != 0 ||
        mbedtls_sha256_update_ret(&context, second, second_size) != 0 ||
        mbedtls_sha256_finish_ret(&context, digest.data()) != 0) {
        digest.fill(0);
    }
    mbedtls_sha256_free(&context);
#else
    std::vector<std::uint8_t> joined;
    joined.reserve(first_size + second_size);
    joined.insert(joined.end(), first, first + first_size);
    joined.insert(joined.end(), second, second + second_size);
    if (CC_SHA256(joined.data(), static_cast<CC_LONG>(joined.size()),
                  digest.data()) == nullptr) {
        digest.fill(0);
    }
#endif
    return digest;
}

bool aes_ige(bool encrypt, const AesKey& key, const AesIv& iv,
             const std::vector<std::uint8_t>& input,
             std::vector<std::uint8_t>& output) {
    if (input.empty() || input.size() % 16 != 0) {
        return false;
    }

#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    mbedtls_aes_context context;
    mbedtls_aes_init(&context);
    const int key_result = encrypt
                               ? mbedtls_aes_setkey_enc(&context, key.data(), 256)
                               : mbedtls_aes_setkey_dec(&context, key.data(), 256);
    if (key_result != 0) {
        mbedtls_aes_free(&context);
        return false;
    }
#endif

    std::array<std::uint8_t, 16> iv1{};
    std::array<std::uint8_t, 16> iv2{};
    std::copy_n(iv.begin(), 16, iv1.begin());
    std::copy_n(iv.begin() + 16, 16, iv2.begin());
    output.resize(input.size());

    std::array<std::uint8_t, 16> mixed{};
    std::array<std::uint8_t, 16> block{};
    for (std::size_t offset = 0; offset < input.size(); offset += 16) {
        if (encrypt) {
            for (std::size_t i = 0; i < 16; ++i) {
                mixed[i] = input[offset + i] ^ iv1[i];
            }
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
            const bool crypt_ok =
                mbedtls_aes_crypt_ecb(&context, MBEDTLS_AES_ENCRYPT,
                                      mixed.data(), block.data()) == 0;
#else
            std::size_t moved = 0;
            const bool crypt_ok =
                CCCrypt(kCCEncrypt, kCCAlgorithmAES, kCCOptionECBMode,
                        key.data(), key.size(), nullptr, mixed.data(),
                        mixed.size(), block.data(), block.size(), &moved) ==
                    kCCSuccess &&
                moved == block.size();
#endif
            if (!crypt_ok) {
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
                mbedtls_aes_free(&context);
#endif
                return false;
            }
            for (std::size_t i = 0; i < 16; ++i) {
                output[offset + i] = block[i] ^ iv2[i];
            }
            std::copy_n(output.begin() + offset, 16, iv1.begin());
            std::copy_n(input.begin() + offset, 16, iv2.begin());
        } else {
            for (std::size_t i = 0; i < 16; ++i) {
                mixed[i] = input[offset + i] ^ iv2[i];
            }
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
            const bool crypt_ok =
                mbedtls_aes_crypt_ecb(&context, MBEDTLS_AES_DECRYPT,
                                      mixed.data(), block.data()) == 0;
#else
            std::size_t moved = 0;
            const bool crypt_ok =
                CCCrypt(kCCDecrypt, kCCAlgorithmAES, kCCOptionECBMode,
                        key.data(), key.size(), nullptr, mixed.data(),
                        mixed.size(), block.data(), block.size(), &moved) ==
                    kCCSuccess &&
                moved == block.size();
#endif
            if (!crypt_ok) {
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
                mbedtls_aes_free(&context);
#endif
                return false;
            }
            for (std::size_t i = 0; i < 16; ++i) {
                output[offset + i] = block[i] ^ iv1[i];
            }
            std::copy_n(input.begin() + offset, 16, iv1.begin());
            std::copy_n(output.begin() + offset, 16, iv2.begin());
        }
    }

#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    mbedtls_aes_free(&context);
#endif
    return true;
}

}  // namespace

bool sha256_digest(const std::uint8_t* data, std::size_t size,
                   Sha256Digest& digest) {
    if (data == nullptr && size != 0) {
        return false;
    }
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    return mbedtls_sha256_ret(data, size, digest.data(), 0) == 0;
#else
    return CC_SHA256(data, static_cast<CC_LONG>(size), digest.data()) !=
           nullptr;
#endif
}

bool sha1_digest(const std::uint8_t* data, std::size_t size,
                 Sha1Digest& digest) {
    if (data == nullptr && size != 0) {
        return false;
    }
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    return mbedtls_sha1_ret(data, size, digest.data()) == 0;
#else
    return CC_SHA1(data, static_cast<CC_LONG>(size), digest.data()) != nullptr;
#endif
}

bool aes_ige_encrypt(const AesKey& key, const AesIv& iv,
                     const std::vector<std::uint8_t>& plain,
                     std::vector<std::uint8_t>& cipher) {
    return aes_ige(true, key, iv, plain, cipher);
}

bool aes_ige_decrypt(const AesKey& key, const AesIv& iv,
                     const std::vector<std::uint8_t>& cipher,
                     std::vector<std::uint8_t>& plain) {
    return aes_ige(false, key, iv, cipher, plain);
}

AuthKeyId derive_auth_key_id(const AuthKey& auth_key) {
    std::array<std::uint8_t, 20> digest{};
    AuthKeyId id{};
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    if (mbedtls_sha1_ret(auth_key.data(), auth_key.size(), digest.data()) == 0) {
#else
    if (CC_SHA1(auth_key.data(), static_cast<CC_LONG>(auth_key.size()),
                digest.data()) != nullptr) {
#endif
        std::copy_n(digest.begin() + 12, id.size(), id.begin());
    }
    return id;
}

MsgKey derive_msg_key(const AuthKey& auth_key,
                      const std::vector<std::uint8_t>& plaintext,
                      bool client_to_server) {
    const std::size_t x = client_to_server ? 0 : 8;
    const Sha256 large = sha256_join(auth_key.data() + 88 + x, 32,
                                    plaintext.data(), plaintext.size());
    MsgKey key{};
    std::copy_n(large.begin() + 8, key.size(), key.begin());
    return key;
}

AesMaterial derive_aes_material(const AuthKey& auth_key,
                                const MsgKey& msg_key,
                                bool client_to_server) {
    const std::size_t x = client_to_server ? 0 : 8;
    const Sha256 a = sha256_join(msg_key.data(), msg_key.size(),
                                auth_key.data() + x, 36);
    const Sha256 b = sha256_join(auth_key.data() + 40 + x, 36,
                                msg_key.data(), msg_key.size());

    AesMaterial result;
    std::copy_n(a.begin(), 8, result.key.begin());
    std::copy_n(b.begin() + 8, 16, result.key.begin() + 8);
    std::copy_n(a.begin() + 24, 8, result.key.begin() + 24);
    std::copy_n(b.begin(), 8, result.iv.begin());
    std::copy_n(a.begin() + 8, 16, result.iv.begin() + 8);
    std::copy_n(b.begin() + 24, 8, result.iv.begin() + 24);
    return result;
}

}  // namespace tg3ds::mtproto
