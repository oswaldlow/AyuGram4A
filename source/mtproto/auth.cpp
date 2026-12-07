#include "tg3ds/mtproto/auth.hpp"

#include "tg3ds/client_config.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

#include "tg3ds/mtproto/abridged.hpp"
#include "tg3ds/mtproto/compression.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_schema_table.hpp"
#include "tg3ds/mtproto/tl_walker.hpp"
#include "tg3ds/platform/network.hpp"

#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
#if defined(__3DS__)
#include <3ds.h>
#elif defined(__SWITCH__)
// Switch. The only kernel call this file makes is svcSleepThread, which libnx
// declares with the identical signature — both consoles run Horizon — so the
// RSA/DH/SRP implementation below needs no other platform adaptation.
#include <switch.h>
#endif
#include <mbedtls/bignum.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#endif

namespace tg3ds::mtproto {
namespace {

[[maybe_unused]] constexpr std::uint32_t kReqPqMulti = 0xbe7e8ef1U;
[[maybe_unused]] constexpr std::uint32_t kResPq = 0x05162463U;
[[maybe_unused]] constexpr std::uint32_t kReqDhParams = 0xd712e4beU;
[[maybe_unused]] constexpr std::uint32_t kServerDhParamsOk = 0xd0e8075cU;
[[maybe_unused]] constexpr std::uint32_t kServerDhInnerData = 0xb5890dbaU;
[[maybe_unused]] constexpr std::uint32_t kSetClientDhParams = 0xf5045f1fU;
[[maybe_unused]] constexpr std::uint32_t kDhGenOk = 0x3bcbf734U;
[[maybe_unused]] constexpr std::uint32_t kDhGenRetry = 0x46dc1fb9U;
[[maybe_unused]] constexpr std::uint32_t kDhGenFail = 0xa69dae02U;
[[maybe_unused]] constexpr std::uint32_t kPqInnerDataDc = 0xa9f55f95U;
[[maybe_unused]] constexpr std::uint32_t kClientDhInnerData = 0x6643b654U;
[[maybe_unused]] constexpr std::uint32_t kVector = 0x1cb5c415U;
[[maybe_unused]] constexpr std::uint32_t kCodeSettings = 0xad253d78U;
[[maybe_unused]] constexpr std::uint32_t kAuthSendCode = 0xa677244fU;
[[maybe_unused]] constexpr std::uint32_t kAuthSignIn = 0x8d52a951U;
[[maybe_unused]] constexpr std::uint32_t kAccountGetPassword = 0x548a30f5U;
[[maybe_unused]] constexpr std::uint32_t kAuthCheckPassword = 0xd18b4d16U;
[[maybe_unused]] constexpr std::uint32_t kInputCheckPasswordSrp = 0xd27ff082U;
constexpr std::uint32_t kHelpGetConfig = 0xc4f9186bU;
constexpr std::uint32_t kAuthExportAuthorization = 0xe5bfffcdU;
constexpr std::uint32_t kAuthImportAuthorization = 0xa57a7dadU;
constexpr std::uint32_t kAuthExportedAuthorization = 0xb434e2b8U;
constexpr std::uint32_t kAuthExportLoginToken = 0xb7e085feU;
constexpr std::uint32_t kAuthImportLoginToken = 0x95ac5ce4U;
// account.getPassword is commonly returned as gzip_packed once the SRP
// parameters make the response large enough to benefit from compression.
constexpr std::uint32_t kGzipPacked = 0x3072cfa1U;

[[maybe_unused]] std::vector<std::uint8_t> join_bytes(
    const std::vector<std::uint8_t>& first,
    const std::vector<std::uint8_t>& second) {
    std::vector<std::uint8_t> result;
    result.reserve(first.size() + second.size());
    result.insert(result.end(), first.begin(), first.end());
    result.insert(result.end(), second.begin(), second.end());
    return result;
}

[[maybe_unused]] std::vector<std::uint8_t> join_bytes(
    const std::vector<std::uint8_t>& first,
    const std::vector<std::uint8_t>& second,
    const std::vector<std::uint8_t>& third) {
    std::vector<std::uint8_t> result = join_bytes(first, second);
    result.insert(result.end(), third.begin(), third.end());
    return result;
}

[[maybe_unused]] bool read_exact_bytes(
    TlReader& reader, std::vector<std::uint8_t>& value, std::size_t size) {
    return reader.get_raw(value, size);
}

class AuthSentCodeVisitor final : public TlVisitor {
public:
    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent_constructor,
                      std::uint16_t parent_field) override {
        (void)depth;
        (void)parent_constructor;
        (void)parent_field;
        if (parent_constructor == tl_schema::ctor::auth_sentCode &&
            parent_field == tl_schema::field::auth_sentCode_type) {
            code_type = constructor;
        }
        if (constructor == tl_schema::ctor::auth_sentCode) {
            saw_sent_code = true;
        } else if (constructor == tl_schema::ctor::auth_sentCodeSuccess) {
            already_authorized = true;
        } else if (constructor == tl_schema::ctor::auth_sentCodePaymentRequired) {
            payment_required = true;
        }
        return true;
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field,
                    std::int64_t value) override {
        // The length is the first field of the app/sms/call code types.
        if (code_type != 0 && constructor == code_type && field == 0) {
            code_length = static_cast<std::int32_t>(value);
        }
        if (constructor == tl_schema::ctor::auth_sentCode &&
            field == tl_schema::field::auth_sentCode_timeout) {
            timeout = static_cast<std::int32_t>(value);
        } else if ((constructor == tl_schema::ctor::user ||
                    constructor == tl_schema::ctor::userEmpty) &&
                   field == (constructor == tl_schema::ctor::user
                                 ? tl_schema::field::user_id
                                 : tl_schema::field::userEmpty_id)) {
            user_id = value;
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field,
                   const std::string& value) override {
        if (constructor == tl_schema::ctor::auth_sentCode &&
            field == tl_schema::field::auth_sentCode_phone_code_hash) {
            phone_code_hash = value;
        }
    }

    bool saw_sent_code = false;
    bool already_authorized = false;
    bool payment_required = false;
    std::string phone_code_hash;
    std::int32_t timeout = 0;
    std::int64_t user_id = 0;
    std::uint32_t code_type = 0;
    std::int32_t code_length = 0;
};

class AuthorizationVisitor final : public TlVisitor {
public:
    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent_constructor,
                      std::uint16_t parent_field) override {
        (void)depth;
        (void)parent_constructor;
        (void)parent_field;
        if (constructor == tl_schema::ctor::auth_authorization) {
            saw_authorization = true;
        } else if (constructor == tl_schema::ctor::auth_authorizationSignUpRequired) {
            sign_up_required = true;
        }
        return true;
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field,
                    std::int64_t value) override {
        if ((constructor == tl_schema::ctor::user ||
             constructor == tl_schema::ctor::userEmpty) &&
            field == (constructor == tl_schema::ctor::user
                          ? tl_schema::field::user_id
                          : tl_schema::field::userEmpty_id)) {
            user_id = value;
        }
    }

    bool saw_authorization = false;
    bool sign_up_required = false;
    std::int64_t user_id = 0;
};

class DcOptionsVisitor final : public TlVisitor {
public:
    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent_constructor,
                      std::uint16_t parent_field) override {
        (void)depth;
        (void)parent_constructor;
        (void)parent_field;
        if (constructor == tl_schema::ctor::dcOption) {
            current = {};
            active = true;
        }
        return true;
    }

    void end_object(std::uint32_t constructor, std::size_t depth) override {
        (void)depth;
        if (constructor == tl_schema::ctor::dcOption && active) {
            if (current.dc_id > 0 && !current.address.empty() &&
                current.port > 0) {
                options.push_back(std::move(current));
            }
            current = {};
            active = false;
        }
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field,
                    std::int64_t value) override {
        if (!active || constructor != tl_schema::ctor::dcOption) return;
        if (field == tl_schema::field::dcOption_flags) {
            const std::uint32_t flags = static_cast<std::uint32_t>(value);
            current.ipv6 = (flags & (1U << 0U)) != 0;
            current.media_only = (flags & (1U << 1U)) != 0;
            current.tcpo_only = (flags & (1U << 2U)) != 0;
            current.cdn = (flags & (1U << 3U)) != 0;
            current.has_secret = (flags & (1U << 10U)) != 0;
        } else if (field == tl_schema::field::dcOption_id) {
            current.dc_id = static_cast<std::int32_t>(value);
        } else if (field == tl_schema::field::dcOption_port && value > 0 &&
                   value <= 65535) {
            current.port = static_cast<std::uint16_t>(value);
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field,
                   const std::string& value) override {
        if (active && constructor == tl_schema::ctor::dcOption &&
            field == tl_schema::field::dcOption_ip_address) {
            current.address = value;
        }
    }

    std::vector<AuthDcOption> options;

private:
    AuthDcOption current;
    bool active = false;
};

class LoginTokenVisitor final : public TlVisitor {
public:
    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent_constructor,
                      std::uint16_t parent_field) override {
        (void)depth;
        (void)parent_constructor;
        (void)parent_field;
        if (constructor == tl_schema::ctor::auth_loginToken) {
            saw_token = true;
            kind = AuthLoginTokenKind::Token;
        } else if (constructor == tl_schema::ctor::auth_loginTokenMigrateTo) {
            saw_token = true;
            kind = AuthLoginTokenKind::MigrateTo;
        } else if (constructor == tl_schema::ctor::auth_loginTokenSuccess) {
            saw_token = true;
            kind = AuthLoginTokenKind::Success;
        }
        return true;
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field,
                    std::int64_t value) override {
        if (constructor == tl_schema::ctor::auth_loginToken &&
            field == tl_schema::field::auth_loginToken_expires) {
            expires = static_cast<std::int32_t>(value);
        } else if (constructor ==
                       tl_schema::ctor::auth_loginTokenMigrateTo &&
                   field ==
                       tl_schema::field::auth_loginTokenMigrateTo_dc_id) {
            dc_id = static_cast<std::int32_t>(value);
        } else if ((constructor == tl_schema::ctor::user ||
                    constructor == tl_schema::ctor::userEmpty) &&
                   field == (constructor == tl_schema::ctor::user
                                 ? tl_schema::field::user_id
                                 : tl_schema::field::userEmpty_id)) {
            user_id = value;
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field,
                   const std::string& value) override {
        const bool direct = constructor == tl_schema::ctor::auth_loginToken &&
                            field == tl_schema::field::auth_loginToken_token;
        const bool migrate =
            constructor == tl_schema::ctor::auth_loginTokenMigrateTo &&
            field == tl_schema::field::auth_loginTokenMigrateTo_token;
        if (direct || migrate) token.assign(value.begin(), value.end());
    }

    bool saw_token = false;
    AuthLoginTokenKind kind = AuthLoginTokenKind::Token;
    std::int32_t expires = 0;
    std::vector<std::uint8_t> token;
    std::int32_t dc_id = 0;
    std::int64_t user_id = 0;
};

class PasswordVisitor final : public TlVisitor {
public:
    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent_constructor,
                      std::uint16_t parent_field) override {
        (void)depth;
        if (parent_constructor != tl_schema::ctor::account_password ||
            parent_field != tl_schema::field::account_password_current_algo) {
            return true;
        }
        if (constructor ==
            tl_schema::ctor::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow) {
            saw_supported_kdf = true;
            in_current_algo = true;
        } else if (constructor == tl_schema::ctor::passwordKdfAlgoUnknown) {
            saw_unknown_kdf = true;
        }
        return true;
    }

    void end_object(std::uint32_t constructor, std::size_t depth) override {
        (void)depth;
        if (constructor ==
            tl_schema::ctor::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow) {
            in_current_algo = false;
        }
    }

    void on_integer(std::uint32_t constructor, std::uint16_t field,
                    std::int64_t value) override {
        if (constructor == tl_schema::ctor::account_password &&
            field == tl_schema::field::account_password_flags) {
            has_password = (static_cast<std::uint32_t>(value) & (1U << 2U)) != 0;
        } else if (constructor == tl_schema::ctor::account_password &&
                   field == tl_schema::field::account_password_srp_id) {
            srp_id = value;
        } else if (constructor ==
                       tl_schema::ctor::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow &&
                   in_current_algo &&
                   field == tl_schema::field::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow_g) {
            g = static_cast<std::int32_t>(value);
        }
    }

    void on_string(std::uint32_t constructor, std::uint16_t field,
                   const std::string& value) override {
        if (constructor == tl_schema::ctor::account_password &&
            field == tl_schema::field::account_password_srp_B) {
            srp_b.assign(value.begin(), value.end());
        } else if (constructor ==
                       tl_schema::ctor::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow &&
                   in_current_algo &&
                   field == tl_schema::field::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow_salt1) {
            salt1.assign(value.begin(), value.end());
        } else if (constructor ==
                       tl_schema::ctor::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow &&
                   in_current_algo &&
                   field == tl_schema::field::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow_salt2) {
            salt2.assign(value.begin(), value.end());
        } else if (constructor ==
                       tl_schema::ctor::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow &&
                   in_current_algo &&
                   field == tl_schema::field::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow_p) {
            prime.assign(value.begin(), value.end());
        }
    }

    bool has_password = false;
    bool saw_supported_kdf = false;
    bool saw_unknown_kdf = false;
    std::int64_t srp_id = 0;
    std::int32_t g = 0;
    std::vector<std::uint8_t> salt1;
    std::vector<std::uint8_t> salt2;
    std::vector<std::uint8_t> prime;
    std::vector<std::uint8_t> srp_b;
    bool in_current_algo = false;
};

bool walk_auth_object(const std::vector<std::uint8_t>& body,
                      std::uint16_t expected_type, TlVisitor& visitor,
                      std::string& error) {
    std::vector<std::uint8_t> unpacked;
    bool compressed = false;
    TlReader peek(body);
    std::uint32_t constructor = 0;
    if (!peek.get_u32(constructor)) {
        error = "Telegram returned an empty auth response";
        return false;
    }
    if (constructor == kGzipPacked) {
        std::vector<std::uint8_t> packed;
        if (!peek.get_bytes(packed) ||
            !unpack_gzip_packed(packed, unpacked, error)) {
            return false;
        }
        TlReader inner(unpacked);
        if (!inner.get_u32(constructor) || constructor == kGzipPacked) {
            error = "Telegram returned a recursively compressed auth response";
            return false;
        }
        compressed = true;
    }
    TlReader reader(compressed ? unpacked : body);
    if (!walk_object(reader, expected_type, &visitor, error) ||
        reader.remaining() != 0) {
        if (error.empty()) error = "Telegram returned trailing auth data";
        return false;
    }
    return true;
}

#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)

struct Mpi {
    mbedtls_mpi value;

    Mpi() { mbedtls_mpi_init(&value); }
    Mpi(const Mpi&) = delete;
    Mpi& operator=(const Mpi&) = delete;
    ~Mpi() { mbedtls_mpi_free(&value); }
};

int mpi_random(void*, unsigned char* output, size_t size) {
    return platform::secure_random(output, size) ? 0 : -1;
}

bool read_mpi(const std::vector<std::uint8_t>& bytes, Mpi& value) {
    return !bytes.empty() &&
           mbedtls_mpi_read_binary(&value.value, bytes.data(), bytes.size()) ==
               0;
}

bool write_mpi_fixed(const Mpi& value, std::vector<std::uint8_t>& bytes,
                     std::size_t size) {
    bytes.assign(size, 0);
    return mbedtls_mpi_write_binary(&value.value, bytes.data(), size) == 0;
}

bool exponentiate(Mpi& result, const Mpi& base, const Mpi& exponent,
                  const Mpi& modulus) {
    Mpi rr;
    return mbedtls_mpi_exp_mod(&result.value, &base.value, &exponent.value,
                               &modulus.value, &rr.value) == 0;
}

bool random_mpi(std::size_t size, Mpi& value) {
    std::vector<std::uint8_t> bytes(size);
    return platform::secure_random(bytes.data(), bytes.size()) &&
           mbedtls_mpi_read_binary(&value.value, bytes.data(), bytes.size()) ==
               0;
}

// Defined below, next to the server key table.
bool decode_hex(const char* text, std::vector<std::uint8_t>& bytes);

// Telegram's long-standing DH prime, verified once against the full safe-prime
// test: 2048 bits, both p and (p - 1) / 2 prime, and p mod 3 == 2 so that the
// generator 3 it is served with is a quadratic residue.
constexpr const char* kKnownDhPrimeHex =
    "c71caeb9c6b1c9048e6c522f70f13f73980d40238e3e21c14934d037563d930f"
    "48198a0aa7c14058229493d22530f4dbfa336f6e0ac925139543aed44cce7c37"
    "20fd51f69458705ac68cd4fe6b6b13abdc9746512969328454f18faf8c595f64"
    "2477fe96bb2a941d5bcd1d4ac8cc49880708fa9b378e3c4f3a9060bee67cf9a4"
    "a4a695811051907e162753b56b0f6b410dba74d8a84b2a14b3144e0ef1284754"
    "fd17ed950d5965b4b9dd46582db1178d169c6bc465b0d6ff9ca3928fef5b9ae4"
    "e418fc15e83ebea0f87fa9ff5eed70050ded2849f47bf959d956850ce929851f"
    "0d8115f635b105ee2e4e15d04b2454bf6f4fadf034b10403119cd8e3b92fcc5b";

bool is_safe_dh_prime(const Mpi& prime, std::string& error) {
    if (mbedtls_mpi_bitlen(&prime.value) != 2048) {
        error = "Telegram returned a non-2048-bit DH prime";
        return false;
    }
    if (mbedtls_mpi_cmp_int(&prime.value, 3) < 0 ||
        mbedtls_mpi_get_bit(&prime.value, 0) == 0) {
        error = "Telegram returned an invalid DH prime";
        return false;
    }

    // Telegram has served this one safe prime for years. Verifying it costs
    // 32 modular exponentiations on 2048-bit numbers, which is under a second
    // on a desktop but 40 seconds to four minutes on ARM11 - long enough that
    // the login screen looks frozen. The value below was checked once with
    // the full test, so recognising it is not a weaker check, only a cached
    // one. Anything unfamiliar still goes through the complete verification,
    // which keeps a future parameter rotation correct.
    {
        std::vector<std::uint8_t> known;
        std::vector<std::uint8_t> actual(256, 0);
        if (decode_hex(kKnownDhPrimeHex, known) &&
            mbedtls_mpi_write_binary(&prime.value, actual.data(),
                                     actual.size()) == 0 &&
            actual == known) {
            return true;
        }
    }

    // The prime is server-supplied, so check both p and (p - 1) / 2.
    Mpi half;
    if (mbedtls_mpi_copy(&half.value, &prime.value) != 0 ||
        mbedtls_mpi_sub_int(&half.value, &half.value, 1) != 0 ||
        mbedtls_mpi_shift_r(&half.value, 1) != 0 ||
        mbedtls_mpi_is_prime_ext(&prime.value, 16, mpi_random, nullptr) != 0 ||
        mbedtls_mpi_is_prime_ext(&half.value, 16, mpi_random, nullptr) != 0) {
        error = "Telegram returned an unsafe DH prime";
        return false;
    }
    return true;
}

// Security guidelines: g must generate the cyclic subgroup of prime order
// (p - 1) / 2, that is, be a quadratic residue mod p. For each generator
// Telegram is allowed to offer, that reduces to a condition on p alone.
bool is_valid_dh_generator(std::int32_t generator, const Mpi& prime) {
    mbedtls_mpi_uint remainder = 0;
    const auto residue = [&](mbedtls_mpi_uint modulus) {
        return mbedtls_mpi_mod_int(&remainder, &prime.value, modulus) == 0;
    };
    switch (generator) {
        case 2: return residue(8) && remainder == 7;
        case 3: return residue(3) && remainder == 2;
        case 4: return true;
        case 5: return residue(5) && (remainder == 1 || remainder == 4);
        case 6: return residue(24) && (remainder == 19 || remainder == 23);
        case 7:
            return residue(7) &&
                   (remainder == 3 || remainder == 5 || remainder == 6);
        default: return false;
    }
}

bool is_safe_dh_value(const Mpi& value, const Mpi& prime) {
    if (mbedtls_mpi_cmp_int(&value.value, 1) <= 0 ||
        mbedtls_mpi_cmp_mpi(&value.value, &prime.value) >= 0) {
        return false;
    }
    Mpi lower;
    Mpi upper;
    if (mbedtls_mpi_lset(&lower.value, 1) != 0 ||
        mbedtls_mpi_shift_l(&lower.value, 1984) != 0 ||
        mbedtls_mpi_sub_mpi(&upper.value, &prime.value, &lower.value) != 0) {
        return false;
    }
    return mbedtls_mpi_cmp_mpi(&value.value, &lower.value) >= 0 &&
           mbedtls_mpi_cmp_mpi(&value.value, &upper.value) <= 0;
}

std::uint64_t read_u64_le(const std::uint8_t* bytes) {
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < sizeof(value); ++index) {
        value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8);
    }
    return value;
}

std::int64_t plain_message_id() {
    static std::uint64_t last_message_id = 0;
    const std::int64_t now = platform::unix_time_microseconds();
    const std::uint64_t seconds =
        static_cast<std::uint64_t>(now / 1000000LL);
    const std::uint64_t micros =
        static_cast<std::uint64_t>(now % 1000000LL);
    const std::uint64_t fraction = (micros << 32U) / 1000000U;
    std::uint64_t value = (seconds << 32U) | (fraction & ~3ULL);
    if (value <= last_message_id) {
        value = last_message_id + 4;
    }
    last_message_id = value;
    return static_cast<std::int64_t>(value);
}

// One millisecond, yielded while waiting on the handshake's replies.
//
// svcSleepThread is a Horizon kernel call and exists on both consoles, but it
// was the last thing in this file that a host build could not satisfy — which
// is why the whole RSA/DH/SRP implementation below used to be unreachable off
// a 3DS. std::this_thread covers every platform equally well for a sleep this
// short, so the console path keeps the direct SVC and everything else stops
// being locked out.
void short_sleep() {
#if defined(__3DS__) || defined(__SWITCH__)
    svcSleepThread(1000000LL);
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
}

bool cancellation_requested(const std::atomic<bool>* cancelled,
                            std::string& error) {
    if (cancelled == nullptr ||
        !cancelled->load(std::memory_order_relaxed)) {
        return false;
    }
    error = "Telegram connection cancelled";
    return true;
}

std::int64_t monotonic_milliseconds() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

bool send_all(platform::TcpSocket& socket,
              const std::vector<std::uint8_t>& packet, std::string& error,
              const std::atomic<bool>* cancelled) {
    std::size_t offset = 0;
    const std::int64_t deadline = monotonic_milliseconds() + 15000;
    while (offset < packet.size()) {
        if (cancellation_requested(cancelled, error)) return false;
        std::size_t sent = 0;
        const platform::IoStatus status = socket.send_some(
            packet.data() + offset, packet.size() - offset, sent, error);
        if (status == platform::IoStatus::Complete && sent > 0) {
            offset += sent;
            continue;
        }
        if (status == platform::IoStatus::WouldBlock) {
            if (monotonic_milliseconds() >= deadline) {
                error = "Telegram auth send timed out";
                return false;
            }
            short_sleep();
            continue;
        }
        if (status == platform::IoStatus::Closed) {
            error = "Telegram closed the auth socket";
        }
        if (error.empty()) error = "Telegram auth send failed";
        return false;
    }
    return true;
}

bool receive_frame(platform::TcpSocket& socket, AbridgedDecoder& decoder,
                   std::vector<std::uint8_t>& frame, std::string& error,
                   const std::atomic<bool>* cancelled) {
    const std::int64_t deadline = monotonic_milliseconds() + 30000;
    while (monotonic_milliseconds() < deadline) {
        if (cancellation_requested(cancelled, error)) return false;
        if (decoder.next_frame(frame) == AbridgedReadResult::FrameReady) {
            return true;
        }
        std::vector<std::uint8_t> bytes;
        const platform::IoStatus status = socket.receive_some(bytes, error);
        if (status == platform::IoStatus::Complete) {
            decoder.feed(bytes);
            if (decoder.failed()) {
                error = "Telegram returned an invalid abridged frame";
                return false;
            }
            continue;
        }
        if (status == platform::IoStatus::WouldBlock) {
            short_sleep();
            continue;
        }
        if (status == platform::IoStatus::Closed) {
            error = "Telegram closed the auth socket";
        }
        if (error.empty()) error = "Telegram auth receive failed";
        return false;
    }
    error = "Telegram auth receive timed out";
    return false;
}

bool send_plain_query(platform::TcpSocket& socket, AbridgedDecoder& decoder,
                      const std::vector<std::uint8_t>& body,
                      std::vector<std::uint8_t>& response, std::string& error,
                      const std::atomic<bool>* cancelled) {
    if (body.empty() || body.size() > 1024 * 1024) {
        error = "Telegram auth query is invalid";
        return false;
    }
    TlWriter writer;
    writer.put_i64(0);  // auth_key_id for the unencrypted handshake
    writer.put_i64(plain_message_id());
    writer.put_i32(static_cast<std::int32_t>(body.size()));
    writer.put_raw(body);
    const std::vector<std::uint8_t> frame = abridged_frame(writer.take());
    if (frame.empty() || !send_all(socket, frame, error, cancelled)) {
        return false;
    }
    return receive_frame(socket, decoder, response, error, cancelled);
}

bool decode_plain_response(const std::vector<std::uint8_t>& frame,
                           std::vector<std::uint8_t>& body,
                           std::string& error) {
    TlReader reader(frame);
    if (frame.size() == sizeof(std::int32_t)) {
        std::int32_t code = 0;
        if (reader.get_i32(code) && code < 0) {
            error = "Telegram rejected auth query (" + std::to_string(code) + ")";
        } else {
            error = "Plain auth: invalid error response";
        }
        return false;
    }
    std::int64_t auth_key_id = 0;
    std::int64_t message_id = 0;
    std::int32_t length = 0;
    if (!reader.get_i64(auth_key_id) || !reader.get_i64(message_id) ||
        !reader.get_i32(length)) {
        error = "Plain auth: short header";
        return false;
    }
    if (auth_key_id != 0) {
        error = "Plain auth: nonzero key id";
        return false;
    }
    if (message_id <= 0) {
        error = "Plain auth: invalid message id";
        return false;
    }
    if (length < 4 || static_cast<std::size_t>(length) != reader.remaining()) {
        error = "Plain auth: body length mismatch";
        return false;
    }
    if (!reader.get_raw(body, static_cast<std::size_t>(length))) {
        error = "Plain auth: truncated body";
        return false;
    }
    return true;
}

std::uint64_t mod_mul_u64(std::uint64_t first, std::uint64_t second,
                          std::uint64_t modulus) {
    if (modulus == 0) return 0;
    if (first == 0 || second == 0) return 0;
    if (first <= UINT64_MAX / second) return (first * second) % modulus;
    // The 3DS ARM11 toolchain has no native 128-bit integer type. Telegram's
    // pq is at most 63 bits, so this exact add-and-double path is bounded and
    // avoids the tempting but lossy floating-point workaround.
    std::uint64_t result = 0;
    first %= modulus;
    while (second != 0) {
        if ((second & 1U) != 0) {
            result = result >= modulus - first ? result - (modulus - first)
                                                : result + first;
        }
        first = first >= modulus - first ? first - (modulus - first)
                                         : first + first;
        second >>= 1U;
    }
    return result;
}

std::uint64_t mod_pow_u64(std::uint64_t base, std::uint64_t exponent,
                          std::uint64_t modulus) {
    std::uint64_t result = 1 % modulus;
    base %= modulus;
    while (exponent != 0) {
        if ((exponent & 1U) != 0) result = mod_mul_u64(result, base, modulus);
        base = mod_mul_u64(base, base, modulus);
        exponent >>= 1U;
    }
    return result;
}

bool is_prime_u64(std::uint64_t value) {
    if (value < 2) return false;
    for (const std::uint64_t prime : {2ULL, 3ULL, 5ULL, 7ULL, 11ULL,
                                      13ULL, 17ULL, 19ULL, 23ULL, 29ULL,
                                      31ULL, 37ULL}) {
        if (value == prime) return true;
        if (value % prime == 0) return false;
    }
    std::uint64_t d = value - 1;
    unsigned shifts = 0;
    while ((d & 1U) == 0) {
        d >>= 1U;
        ++shifts;
    }
    constexpr std::uint64_t bases[] = {
        2ULL, 325ULL, 9375ULL, 28178ULL, 450775ULL, 9780504ULL,
        1795265022ULL};
    for (const std::uint64_t base : bases) {
        if (base % value == 0) continue;
        std::uint64_t x = mod_pow_u64(base, d, value);
        if (x == 1 || x == value - 1) continue;
        bool witness = true;
        for (unsigned round = 1; round < shifts; ++round) {
            x = mod_mul_u64(x, x, value);
            if (x == value - 1) {
                witness = false;
                break;
            }
        }
        if (witness) return false;
    }
    return true;
}

std::uint64_t pollard_rho(std::uint64_t value) {
    if ((value & 1U) == 0) return 2;
    if (value % 3U == 0) return 3;
    for (int attempt = 0; attempt < 32; ++attempt) {
        std::uint64_t random = 0;
        (void)platform::secure_random(reinterpret_cast<std::uint8_t*>(&random),
                                       sizeof(random));
        std::uint64_t c = random % (value - 1) + 1;
        (void)platform::secure_random(reinterpret_cast<std::uint8_t*>(&random),
                                       sizeof(random));
        std::uint64_t x = random % (value - 2) + 2;
        std::uint64_t y = x;
        std::uint64_t divisor = 1;
        for (std::uint32_t iteration = 0;
             iteration < 1000000U && divisor == 1; ++iteration) {
            const auto next = [value, c](std::uint64_t current) {
                const std::uint64_t square =
                    mod_mul_u64(current, current, value);
                return square >= value - c ? square - (value - c)
                                           : square + c;
            };
            x = next(x);
            y = next(next(y));
            const std::uint64_t difference = x > y ? x - y : y - x;
            divisor = std::gcd(difference, value);
        }
        if (divisor > 1 && divisor < value) return divisor;
    }
    return 0;
}

bool factor_u64(std::uint64_t value, std::vector<std::uint64_t>& factors) {
    if (value == 1) return true;
    if (is_prime_u64(value)) {
        factors.push_back(value);
        return true;
    }
    const std::uint64_t divisor = pollard_rho(value);
    return divisor != 0 && factor_u64(divisor, factors) &&
           factor_u64(value / divisor, factors);
}

std::vector<std::uint8_t> integer_bytes(std::uint64_t value) {
    std::vector<std::uint8_t> bytes;
    do {
        bytes.push_back(static_cast<std::uint8_t>(value & 0xffU));
        value >>= 8U;
    } while (value != 0);
    std::reverse(bytes.begin(), bytes.end());
    return bytes;
}

struct ServerRsaKey {
    std::uint64_t fingerprint;
    const char* modulus_hex;
};

// Telegram's current production keys. The fingerprint is independently
// advertised by resPQ; the modulus is used only when that exact fingerprint
// appears in the server response.
constexpr ServerRsaKey kServerRsaKeys[] = {
    // Telegram's current production key. RSA_PAD is accepted with this key;
    // keep it first so a server response offering both current and legacy
    // fingerprints never makes the handshake fall back to the legacy key.
    {0xd09d1d85de64fd85ULL,
     "e8bb3305c0b52c6cf2afdf7637313489e63e05268e5badb601af417786472e5f93b85438968e20e6729a301c0afc121bf7151f834436f7fda680847a66bf64accec78ee21c0b316f0edafe2f41908da7bd1f4a5107638eeb67040ace472a14f90d9f7c2b7def99688ba3073adb5750bb02964902a359fe745d8170e36876d4fd8a5d41b2a76cbff9a13267eb9580b2d06d10357448d20d9da2191cb5d8c93982961cdfdeda629e37f1fb09a0722027696032fe61ed663db7a37f6f263d370f69db53a0dc0a1748bdaaff6209d5645485e6e001d1953255757e4b8e42813347b11da6ab500fd0ace7e6dfa3736199ccaf9397ed0745a427dcfa6cd67bcb1acff3"},
    {0x0bc35f3509f7b7a5ULL,
     "aeec36c8ffc109cb099624685b97815415657bd76d8c9c3e398103d7ad16c9bba6f525ed0412d7ae2c2de2b44e77d72cbf4b7438709a4e646a05c43427c7f184debf72947519680e651500890c6832796dd11f772c25ff8f576755afe055b0a3752c696eb7d8da0d8be1faf38c9bdd97ce0a77d3916230c4032167100edd0f9e7a3a9b602d04367b689536af0d64b613ccba7962939d3b57682beb6dae5b608130b2e52aca78ba023cf6ce806b1dc49c72cf928a7199d22e3d7ac84e47bc9427d0236945d10dbd15177bab413fbf0edfda09f014c7a7da088dde9759702ca760af2b8e4e97cc055c617bd74c3d97008635b98dc4d621b4891da9fb0473047927"},
    {0x15ae5fa8b5529542ULL,
     "bdf2c77d81f6afd47bd30f29ac76e55adfe70e487e5e48297e5a9055c9c07d2b93b4ed3994d3eca5098bf18d978d54f8b7c713eb10247607e69af9ef44f38e28f8b439f257a11572945cc0406fe3f37bb92b79112db69eedf2dc71584a661638ea5becb9e23585074b80d57d9f5710dd30d2da940e0ada2f1b878397dc1a72b5ce2531b6f7dd158e09c828d03450ca0ff8a174deacebcaa22dde84ef66ad370f259d18af806638012da0ca4a70baa83d9c158f3552bc9158e69bf332a45809e1c36905a5caa12348dd57941a482131be7b2355a5f4635374f3bd3ddf5ff925bf4809ee27c1e67d9120c5fe08a9de458b1b4a3c5d0a428437f2beca81f4e2d5ff"},
    {0xaeae98e13cd7f94fULL,
     "b3f762b739be98f343eb1921cf0148cfa27ff7af02b6471213fed9daa0098976e667750324f1abcea4c31e43b7d11f1579133f2b3d9fe27474e462058884e5e1b123be9cbbc6a443b2925c08520e7325e6f1a6d50e117eb61ea49d2534c8bb4d2ae4153fabe832b9edf4c5755fdd8b19940b81d1d96cf433d19e6a22968a85dc80f0312f596bd2530c1cfb28b5fe019ac9bc25cd9c2a5d8a0f3a1c0c79bcca524d315b5e21b5c26b46babe3d75d06d1cd33329ec782a0f22891ed1db42a1d6c0dea431428bc4d7aabdcf3e0eb6fda4e23eb7733e7727e9a1915580796c55188d2596d2665ad1182ba7abf15aaa5a8b779ea996317a20ae044b820bff35b6e8a1"},
    {0x5a181b2235057d98ULL,
     "be6a71558ee577ff03023cfa17aab4e6c86383cff8a7ad38edb9fafe6f323f2d5106cbc8cafb83b869cffd1ccf121cd743d509e589e68765c96601e813dc5b9dfc4be415c7a6526132d0035ca33d6d6075d4f535122a1cdfe017041f1088d1419f65c8e5490ee613e16dbf662698c0f54870f0475fa893fc41eb55b08ff1ac211bc045ded31be27d12c96d8d3cfc6a7ae8aa50bf2ee0f30ed507cc2581e3dec56de94f5dc0a7abee0be990b893f2887bd2c6310a1e0a9e3e38bd34fded2541508dc102a9c9b4c95effd9dd2dfe96c29be647d6c69d66ca500843cfaed6e440196f1dbe0e2e22163c61ca48c79116fa77216726749a976a1c4b0944b5121e8c01"},
#if TG3DS_TEST_DC
    // Test-environment key. It is compiled in only for a test build, so a
    // production handshake can never be steered onto the test fingerprint.
    {0xb25898df208d2603ULL,
     "c8c11d635691fac091dd9489aedced2932aa8a0bcefef05fa800892d9b52ed03200865c9e97211cb2ee6c7ae96d3fb0e15aeffd66019b44a08a240cfdd2868a85e1f54d6fa5deaa041f6941ddf302690d61dc476385c2fa655142353cb4e4b59f6e5b6584db76fe8b1370263246c010c93d011014113ebdf987d093f9d37c2be48352d69a1683f8f6e6c2167983c761e3ab169fde5daaa12123fa1beab621e4da5935e9c198f82f35eae583a99386d8110ea6bd1abb0f568759f62694419ea5f69847c43462abef858b4cb5edc84e7b9226cd7bd7e183aa974a712c079dde85b9dc063b8a5c08e8f859c0ee5dcd824c7807f20153361a7f63cfd2a433a1be7f5"},
#endif
};

std::uint8_t hex_value(char value) {
    if (value >= '0' && value <= '9') return static_cast<std::uint8_t>(value - '0');
    if (value >= 'a' && value <= 'f') return static_cast<std::uint8_t>(value - 'a' + 10);
    if (value >= 'A' && value <= 'F') return static_cast<std::uint8_t>(value - 'A' + 10);
    return 0xffU;
}

bool decode_hex(const char* text, std::vector<std::uint8_t>& bytes) {
    const std::string value(text == nullptr ? "" : text);
    if (value.size() != 512 || (value.size() & 1U) != 0) return false;
    bytes.resize(value.size() / 2);
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        const std::uint8_t high = hex_value(value[index * 2]);
        const std::uint8_t low = hex_value(value[index * 2 + 1]);
        if (high == 0xffU || low == 0xffU) return false;
        bytes[index] = static_cast<std::uint8_t>((high << 4U) | low);
    }
    return true;
}

const ServerRsaKey* find_server_rsa_key(
    const std::vector<std::int64_t>& fingerprints,
    std::vector<std::uint8_t>& modulus) {
    for (const std::int64_t fingerprint : fingerprints) {
        const std::uint64_t bits = static_cast<std::uint64_t>(fingerprint);
        for (const ServerRsaKey& key : kServerRsaKeys) {
            if (key.fingerprint == bits && decode_hex(key.modulus_hex, modulus)) {
                return &key;
            }
        }
    }
    return nullptr;
}

bool rsa_public_encrypt(const std::vector<std::uint8_t>& input,
                        const std::vector<std::uint8_t>& modulus,
                        std::vector<std::uint8_t>& output) {
    if (input.size() != 256 || modulus.size() != 256) return false;
    Mpi n;
    Mpi e;
    Mpi message;
    Mpi encrypted;
    Mpi rr;
    const std::array<std::uint8_t, 3> exponent{{1, 0, 1}};
    if (mbedtls_mpi_read_binary(&n.value, modulus.data(), modulus.size()) != 0 ||
        mbedtls_mpi_read_binary(&e.value, exponent.data(), exponent.size()) != 0 ||
        mbedtls_mpi_read_binary(&message.value, input.data(), input.size()) != 0 ||
        mbedtls_mpi_cmp_mpi(&message.value, &n.value) >= 0 ||
        mbedtls_mpi_exp_mod(&encrypted.value, &message.value, &e.value,
                            &n.value, &rr.value) != 0) {
        return false;
    }
    output.assign(256, 0);
    return mbedtls_mpi_write_binary(&encrypted.value, output.data(),
                                    output.size()) == 0;
}

bool make_rsa_pad(const std::vector<std::uint8_t>& data,
                  const std::vector<std::uint8_t>& modulus,
                  std::vector<std::uint8_t>& encrypted, std::string& error) {
    if (data.empty() || data.size() > 144) {
        error = "Telegram auth payload is too large for RSA";
        return false;
    }
    Mpi modulus_mpi;
    if (mbedtls_mpi_read_binary(&modulus_mpi.value, modulus.data(),
                                modulus.size()) != 0) {
        error = "Telegram RSA modulus is invalid";
        return false;
    }
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::vector<std::uint8_t> data_with_padding(192, 0);
        std::copy(data.begin(), data.end(), data_with_padding.begin());
        if (!platform::secure_random(
                data_with_padding.data() + data.size(),
                data_with_padding.size() - data.size())) {
            error = "secure random failed during Telegram login";
            return false;
        }
        std::vector<std::uint8_t> data_pad_reversed = data_with_padding;
        std::reverse(data_pad_reversed.begin(), data_pad_reversed.end());

        std::vector<std::uint8_t> temporary_key(32);
        if (!platform::secure_random(temporary_key.data(),
                                      temporary_key.size())) {
            error = "secure random failed during Telegram login";
            return false;
        }
        const std::vector<std::uint8_t> key_and_data =
            join_bytes(temporary_key, data_with_padding);
        Sha256Digest hash{};
        if (!sha256_digest(key_and_data.data(), key_and_data.size(), hash)) {
            error = "SHA-256 failed during Telegram login";
            return false;
        }
        std::vector<std::uint8_t> data_with_hash = data_pad_reversed;
        data_with_hash.insert(data_with_hash.end(), hash.begin(), hash.end());
        AesKey aes_key{};
        std::copy(temporary_key.begin(), temporary_key.end(), aes_key.begin());
        AesIv zero_iv{};
        std::vector<std::uint8_t> aes_encrypted;
        if (!aes_ige_encrypt(aes_key, zero_iv, data_with_hash, aes_encrypted)) {
            error = "AES-IGE failed during Telegram login";
            return false;
        }
        Sha256Digest encrypted_hash{};
        if (!sha256_digest(aes_encrypted.data(), aes_encrypted.size(),
                           encrypted_hash)) {
            error = "SHA-256 failed during Telegram login";
            return false;
        }
        std::vector<std::uint8_t> rsa_input = temporary_key;
        for (std::size_t index = 0; index < rsa_input.size(); ++index) {
            rsa_input[index] ^= encrypted_hash[index];
        }
        rsa_input.insert(rsa_input.end(), aes_encrypted.begin(),
                         aes_encrypted.end());
        Mpi candidate;
        if (mbedtls_mpi_read_binary(&candidate.value, rsa_input.data(),
                                    rsa_input.size()) != 0 ||
            mbedtls_mpi_cmp_mpi(&candidate.value, &modulus_mpi.value) >= 0) {
            continue;
        }
        if (rsa_public_encrypt(rsa_input, modulus, encrypted)) return true;
    }
    error = "Telegram RSA padding could not produce a valid block";
    return false;
}

bool parse_res_pq(const std::vector<std::uint8_t>& body,
                  const std::vector<std::uint8_t>& nonce,
                  std::vector<std::uint8_t>& server_nonce,
                  std::vector<std::uint8_t>& pq,
                  std::vector<std::int64_t>& fingerprints,
                  std::string& error) {
    TlReader reader(body);
    std::uint32_t constructor = 0;
    std::vector<std::uint8_t> received_nonce;
    std::uint32_t vector_constructor = 0;
    std::int32_t count = 0;
    if (!reader.get_u32(constructor) || constructor != kResPq ||
        !read_exact_bytes(reader, received_nonce, 16) ||
        received_nonce != nonce || !read_exact_bytes(reader, server_nonce, 16) ||
        !reader.get_bytes(pq) || pq.empty() ||
        !reader.get_u32(vector_constructor) || vector_constructor != kVector ||
        !reader.get_i32(count) || count <= 0 || count > 32 ||
        static_cast<std::size_t>(count) * sizeof(std::int64_t) >
            reader.remaining()) {
        error = "Telegram returned a malformed resPQ";
        return false;
    }
    fingerprints.clear();
    fingerprints.reserve(static_cast<std::size_t>(count));
    for (std::int32_t index = 0; index < count; ++index) {
        std::int64_t fingerprint = 0;
        if (!reader.get_i64(fingerprint)) {
            error = "Telegram returned truncated RSA fingerprints";
            return false;
        }
        fingerprints.push_back(fingerprint);
    }
    if (reader.remaining() != 0) {
        error = "Telegram returned trailing resPQ data";
        return false;
    }
    return true;
}

bool make_tmp_aes_material(const std::vector<std::uint8_t>& new_nonce,
                           const std::vector<std::uint8_t>& server_nonce,
                           AesKey& key, AesIv& iv) {
    if (new_nonce.size() != 32 || server_nonce.size() != 16) return false;
    const std::vector<std::uint8_t> first =
        join_bytes(new_nonce, server_nonce);
    const std::vector<std::uint8_t> second =
        join_bytes(server_nonce, new_nonce);
    const std::vector<std::uint8_t> third =
        join_bytes(new_nonce, new_nonce);
    Sha1Digest hash1{};
    Sha1Digest hash2{};
    Sha1Digest hash3{};
    if (!sha1_digest(first.data(), first.size(), hash1) ||
        !sha1_digest(second.data(), second.size(), hash2) ||
        !sha1_digest(third.data(), third.size(), hash3)) {
        return false;
    }
    std::copy(hash1.begin(), hash1.end(), key.begin());
    std::copy_n(hash2.begin(), 12, key.begin() + 20);
    std::copy(hash2.begin() + 12, hash2.end(), iv.begin());
    std::copy(hash3.begin(), hash3.end(), iv.begin() + 8);
    std::copy_n(new_nonce.begin(), 4, iv.begin() + 28);
    return true;
}

bool parse_server_dh_inner(const std::vector<std::uint8_t>& decrypted,
                           const std::vector<std::uint8_t>& nonce,
                           const std::vector<std::uint8_t>& server_nonce,
                           Mpi& prime, Mpi& ga, std::int32_t& generator,
                           std::int32_t& server_time, std::string& error) {
    if (decrypted.size() < 20) {
        error = "Telegram returned a short DH answer";
        return false;
    }
    TlReader reader(decrypted);
    std::vector<std::uint8_t> expected_hash;
    if (!reader.get_raw(expected_hash, 20)) {
        error = "Telegram returned a malformed DH answer";
        return false;
    }
    const std::size_t before_body = reader.remaining();
    std::uint32_t constructor = 0;
    std::vector<std::uint8_t> received_nonce;
    std::vector<std::uint8_t> received_server_nonce;
    std::vector<std::uint8_t> prime_bytes;
    std::vector<std::uint8_t> ga_bytes;
    if (!reader.get_u32(constructor) || constructor != kServerDhInnerData ||
        !read_exact_bytes(reader, received_nonce, 16) ||
        received_nonce != nonce ||
        !read_exact_bytes(reader, received_server_nonce, 16) ||
        received_server_nonce != server_nonce || !reader.get_i32(generator) ||
        !reader.get_bytes(prime_bytes) || !reader.get_bytes(ga_bytes) ||
        !reader.get_i32(server_time)) {
        error = "Telegram returned a malformed DH inner data";
        return false;
    }
    const std::size_t body_size = before_body - reader.remaining();
    Sha1Digest calculated_hash{};
    if (!sha1_digest(decrypted.data() + 20, body_size, calculated_hash) ||
        !std::equal(calculated_hash.begin(), calculated_hash.end(),
                    expected_hash.begin())) {
        error = "Telegram DH answer hash mismatch";
        return false;
    }
    if (!read_mpi(prime_bytes, prime) || !read_mpi(ga_bytes, ga) ||
        !is_safe_dh_prime(prime, error) || !is_safe_dh_value(ga, prime)) {
        if (error.empty()) error = "Telegram returned unsafe DH values";
        return false;
    }
    if (generator < 2 || generator > 7 ||
        !is_valid_dh_generator(generator, prime)) {
        error = "Telegram returned an invalid DH generator";
        return false;
    }
    Mpi exponent;
    if (mbedtls_mpi_copy(&exponent.value, &prime.value) != 0 ||
        mbedtls_mpi_sub_int(&exponent.value, &exponent.value, 1) != 0 ||
        mbedtls_mpi_shift_r(&exponent.value, 1) != 0) {
        error = "DH subgroup validation failed";
        return false;
    }
    Mpi generator_mpi;
    Mpi subgroup;
    if (mbedtls_mpi_lset(&generator_mpi.value, generator) != 0 ||
        !exponentiate(subgroup, generator_mpi, exponent, prime) ||
        mbedtls_mpi_cmp_int(&subgroup.value, 1) != 0) {
        error = "Telegram returned an invalid DH subgroup";
        return false;
    }
    return true;
}

std::vector<std::uint8_t> make_dh_inner(
    const std::vector<std::uint8_t>& nonce,
    const std::vector<std::uint8_t>& server_nonce, std::int64_t retry_id,
    const std::vector<std::uint8_t>& gb) {
    TlWriter writer;
    writer.put_u32(kClientDhInnerData);
    writer.put_raw(nonce);
    writer.put_raw(server_nonce);
    writer.put_i64(retry_id);
    writer.put_bytes(gb);
    return writer.take();
}

std::vector<std::uint8_t> encrypt_dh_inner(
    const std::vector<std::uint8_t>& inner, const AesKey& key,
    const AesIv& iv, std::string& error) {
    Sha1Digest hash{};
    if (!sha1_digest(inner.data(), inner.size(), hash)) {
        error = "SHA-1 failed during Telegram login";
        return {};
    }
    std::vector<std::uint8_t> plain(hash.begin(), hash.end());
    plain.insert(plain.end(), inner.begin(), inner.end());
    const std::size_t padding = (16 - (plain.size() % 16)) % 16;
    const std::size_t old_size = plain.size();
    plain.resize(old_size + padding);
    if (padding != 0 &&
        !platform::secure_random(plain.data() + old_size, padding)) {
        error = "secure random failed during Telegram login";
        return {};
    }
    std::vector<std::uint8_t> encrypted;
    if (!aes_ige_encrypt(key, iv, plain, encrypted)) {
        error = "AES-IGE failed during Telegram login";
        return {};
    }
    return encrypted;
}

bool parse_dh_generation(const std::vector<std::uint8_t>& body,
                         const std::vector<std::uint8_t>& nonce,
                         const std::vector<std::uint8_t>& server_nonce,
                         std::vector<std::uint8_t>& nonce_hash,
                         std::uint32_t& constructor, std::string& error) {
    TlReader reader(body);
    std::vector<std::uint8_t> received_nonce;
    std::vector<std::uint8_t> received_server_nonce;
    if (!reader.get_u32(constructor) ||
        !read_exact_bytes(reader, received_nonce, 16) ||
        !read_exact_bytes(reader, received_server_nonce, 16) ||
        received_nonce != nonce || received_server_nonce != server_nonce ||
        !read_exact_bytes(reader, nonce_hash, 16) || reader.remaining() != 0) {
        error = "Telegram returned a malformed DH generation result";
        return false;
    }
    if (constructor != kDhGenOk && constructor != kDhGenRetry &&
        constructor != kDhGenFail) {
        error = "Telegram returned an unknown DH generation result";
        return false;
    }
    return true;
}

std::vector<std::uint8_t> new_nonce_hash(
    const std::vector<std::uint8_t>& new_nonce, std::uint8_t number,
    const AuthKey& auth_key) {
    Sha1Digest auth_digest{};
    if (!sha1_digest(auth_key.data(), auth_key.size(), auth_digest)) return {};
    std::vector<std::uint8_t> input = new_nonce;
    input.push_back(number);
    input.insert(input.end(), auth_digest.begin(), auth_digest.begin() + 8);
    Sha1Digest result{};
    if (!sha1_digest(input.data(), input.size(), result)) return {};
    return std::vector<std::uint8_t>(result.begin() + 4, result.begin() + 20);
}

bool do_auth_key_exchange(const std::string& address, std::uint16_t port,
                          std::int32_t dc_id, AuthKey& auth_key,
                          std::int64_t& time_offset, std::int64_t& server_salt,
                          std::string& error,
                          const std::atomic<bool>* cancelled) {
    platform::TcpSocket socket;
    // The socket's native 3DS connect worker uses the same blocking socket
    // path that works on hardware, but publishes its descriptor so cancelling
    // this outer auth worker can interrupt Home/sleep/exit immediately.
    // An MTProto proxy routes by DC id; test DCs are addressed as id+10000,
    // matching the dc field of p_q_inner_data below.
    const std::int32_t route_dc =
        client_config::kUseTestEnvironment ? dc_id + 10000 : dc_id;
    platform::IoStatus status =
        socket.begin_connect_ipv4(address, port, error, route_dc);
    const std::int64_t connect_deadline = monotonic_milliseconds() + 15000;
    while (status == platform::IoStatus::WouldBlock) {
        if (cancellation_requested(cancelled, error)) {
            socket.close();
            return false;
        }
        if (monotonic_milliseconds() >= connect_deadline) {
            error = "Telegram auth connection timed out";
            socket.close();
            return false;
        }
        short_sleep();
        status = socket.poll_connect(error);
    }
    if (status == platform::IoStatus::Error) return false;
    if (status != platform::IoStatus::Complete) {
        if (error.empty()) error = "Telegram auth connection failed";
        return false;
    }
    const std::vector<std::uint8_t> preamble = abridged_preamble();
    if (!send_all(socket, preamble, error, cancelled)) return false;
    AbridgedDecoder decoder;

    std::vector<std::uint8_t> nonce(16);
    if (!platform::secure_random(nonce.data(), nonce.size())) {
        error = "secure random failed during Telegram login";
        return false;
    }
    TlWriter pq_request;
    pq_request.put_u32(kReqPqMulti);
    pq_request.put_raw(nonce);
    std::vector<std::uint8_t> frame;
    if (!send_plain_query(socket, decoder, pq_request.take(), frame, error,
                          cancelled)) {
        return false;
    }
    std::vector<std::uint8_t> body;
    if (!decode_plain_response(frame, body, error)) {
        error = "resPQ: " + error;
        return false;
    }
    std::vector<std::uint8_t> server_nonce;
    std::vector<std::uint8_t> pq;
    std::vector<std::int64_t> fingerprints;
    if (!parse_res_pq(body, nonce, server_nonce, pq, fingerprints, error)) {
        return false;
    }

    if (pq.size() > sizeof(std::uint64_t)) {
        error = "Telegram returned an oversized pq";
        return false;
    }
    std::uint64_t pq_value = 0;
    for (const std::uint8_t byte : pq) {
        if (pq_value > (UINT64_MAX >> 8U)) {
            error = "Telegram returned an invalid pq";
            return false;
        }
        pq_value = (pq_value << 8U) | byte;
    }
    std::vector<std::uint64_t> factors;
    if (pq_value < 15 || !factor_u64(pq_value, factors) || factors.size() != 2) {
        error = "Could not factor Telegram pq";
        return false;
    }
    std::sort(factors.begin(), factors.end());
    const std::vector<std::uint8_t> p = integer_bytes(factors[0]);
    const std::vector<std::uint8_t> q = integer_bytes(factors[1]);
    std::vector<std::uint8_t> new_nonce(32);
    if (!platform::secure_random(new_nonce.data(), new_nonce.size())) {
        error = "secure random failed during Telegram login";
        return false;
    }
    std::vector<std::uint8_t> modulus;
    const ServerRsaKey* rsa_key =
        find_server_rsa_key(fingerprints, modulus);
    if (rsa_key == nullptr) {
        error = "Telegram offered no supported RSA key";
        return false;
    }
    TlWriter inner_writer;
    inner_writer.put_u32(kPqInnerDataDc);
    inner_writer.put_bytes(pq);
    inner_writer.put_bytes(p);
    inner_writer.put_bytes(q);
    inner_writer.put_raw(nonce);
    inner_writer.put_raw(server_nonce);
    inner_writer.put_raw(new_nonce);
    // The dc field is not simply the DC id: Telegram requires 10000 to be
    // added when talking to a test server, and the value to be negated for a
    // media DC. Sending the plain id to a test DC is rejected at the
    // transport layer with -444, "invalid DC", before any DH answer.
    inner_writer.put_i32(client_config::kUseTestEnvironment ? dc_id + 10000
                                                            : dc_id);
    const std::vector<std::uint8_t> inner = inner_writer.take();
    std::vector<std::uint8_t> encrypted_data;
    if (!make_rsa_pad(inner, modulus, encrypted_data, error)) return false;

    TlWriter dh_request;
    dh_request.put_u32(kReqDhParams);
    dh_request.put_raw(nonce);
    dh_request.put_raw(server_nonce);
    dh_request.put_bytes(p);
    dh_request.put_bytes(q);
    dh_request.put_u64(rsa_key->fingerprint);
    dh_request.put_bytes(encrypted_data);
    if (!send_plain_query(socket, decoder, dh_request.take(), frame, error,
                          cancelled)) {
        error = "dhParams: " + error;
        return false;
    }
    if (!decode_plain_response(frame, body, error)) {
        error = "dhParams: " + error;
        return false;
    }
    TlReader dh_response(body);
    std::uint32_t dh_constructor = 0;
    std::vector<std::uint8_t> received_nonce;
    std::vector<std::uint8_t> received_server_nonce;
    std::vector<std::uint8_t> encrypted_answer;
    if (!dh_response.get_u32(dh_constructor) ||
        dh_constructor != kServerDhParamsOk ||
        !read_exact_bytes(dh_response, received_nonce, 16) ||
        !read_exact_bytes(dh_response, received_server_nonce, 16) ||
        received_nonce != nonce || received_server_nonce != server_nonce ||
        !dh_response.get_bytes(encrypted_answer) ||
        encrypted_answer.empty() || (encrypted_answer.size() % 16) != 0 ||
        dh_response.remaining() != 0) {
        error = "Telegram returned a malformed server DH parameters result";
        return false;
    }
    AesKey temporary_key{};
    AesIv temporary_iv{};
    if (!make_tmp_aes_material(new_nonce, server_nonce, temporary_key,
                               temporary_iv)) {
        error = "Could not derive Telegram temporary AES key";
        return false;
    }
    std::vector<std::uint8_t> decrypted_answer;
    if (!aes_ige_decrypt(temporary_key, temporary_iv, encrypted_answer,
                         decrypted_answer)) {
        error = "Could not decrypt Telegram DH parameters";
        return false;
    }
    Mpi prime;
    Mpi ga;
    std::int32_t generator = 0;
    std::int32_t server_time = 0;
    if (!parse_server_dh_inner(decrypted_answer, nonce, server_nonce, prime, ga,
                               generator, server_time, error)) {
        return false;
    }
    Mpi generator_mpi;
    if (mbedtls_mpi_lset(&generator_mpi.value, generator) != 0) {
        error = "Could not initialize Telegram DH generator";
        return false;
    }

    std::int64_t retry_id = 0;
    for (int attempt = 0; attempt < 3; ++attempt) {
        Mpi b;
        Mpi gb;
        Mpi gab;
        if (!random_mpi(256, b) || !exponentiate(gb, generator_mpi, b, prime) ||
            !is_safe_dh_value(gb, prime) || !exponentiate(gab, ga, b, prime) ||
            !is_safe_dh_value(gab, prime)) {
            error = "Could not create safe Telegram DH values";
            return false;
        }
        std::vector<std::uint8_t> gb_bytes;
        if (!write_mpi_fixed(gb, gb_bytes, 256)) {
            error = "Could not serialize Telegram DH value";
            return false;
        }
        const std::vector<std::uint8_t> dh_inner =
            make_dh_inner(nonce, server_nonce, retry_id, gb_bytes);
        const std::vector<std::uint8_t> encrypted_dh =
            encrypt_dh_inner(dh_inner, temporary_key, temporary_iv, error);
        if (encrypted_dh.empty()) return false;
        TlWriter set_dh;
        set_dh.put_u32(kSetClientDhParams);
        set_dh.put_raw(nonce);
        set_dh.put_raw(server_nonce);
        set_dh.put_bytes(encrypted_dh);
        if (!send_plain_query(socket, decoder, set_dh.take(), frame, error,
                              cancelled)) {
            error = "setDh: " + error;
            return false;
        }
        if (!decode_plain_response(frame, body, error)) {
            error = "setDh: " + error;
            return false;
        }
        std::vector<std::uint8_t> response_hash;
        if (!parse_dh_generation(body, nonce, server_nonce, response_hash,
                                 dh_constructor, error)) {
            return false;
        }
        auth_key = {};
        std::vector<std::uint8_t> auth_key_bytes;
        if (!write_mpi_fixed(gab, auth_key_bytes, auth_key.size())) {
            error = "Could not serialize Telegram auth key";
            return false;
        }
        std::copy(auth_key_bytes.begin(), auth_key_bytes.end(), auth_key.begin());
        const std::vector<std::uint8_t> expected_hash = new_nonce_hash(
            new_nonce, dh_constructor == kDhGenOk
                           ? 1
                           : (dh_constructor == kDhGenRetry ? 2 : 3),
            auth_key);
        if (expected_hash != response_hash) {
            error = "Telegram DH generation hash mismatch";
            return false;
        }
        if (dh_constructor == kDhGenOk) {
            std::array<std::uint8_t, 8> salt_bytes{};
            for (std::size_t index = 0; index < salt_bytes.size(); ++index) {
                salt_bytes[index] = new_nonce[index] ^ server_nonce[index];
            }
            server_salt = static_cast<std::int64_t>(read_u64_le(salt_bytes.data()));
            time_offset = static_cast<std::int64_t>(server_time) -
                          platform::unix_time_microseconds() / 1000000LL;
            error.clear();
            return true;
        }
        if (dh_constructor == kDhGenFail) {
            error = "Telegram rejected the DH key exchange";
            return false;
        }
        Sha1Digest key_digest{};
        if (!sha1_digest(auth_key.data(), auth_key.size(), key_digest)) {
            error = "SHA-1 failed during Telegram login";
            return false;
        }
        retry_id = static_cast<std::int64_t>(read_u64_le(key_digest.data()));
    }
    error = "Telegram DH key exchange needs too many retries";
    return false;
}

bool compute_password_srp(const AuthPassword& password,
                          const std::string& plain_password,
                          std::vector<std::uint8_t>& A_bytes,
                          std::vector<std::uint8_t>& M1_bytes,
                          std::string& error) {
    if (!password.has_password || password.srp_id == 0 || password.g < 2 ||
        password.p.empty() || password.srp_B.empty() || password.salt1.empty() ||
        password.salt2.empty()) {
        error = "Telegram returned incomplete two-step verification parameters";
        return false;
    }
    Mpi prime;
    Mpi B;
    if (!read_mpi(password.p, prime) || !read_mpi(password.srp_B, B) ||
        !is_safe_dh_prime(prime, error) ||
        !is_valid_dh_generator(password.g, prime) ||
        !is_safe_dh_value(B, prime)) {
        error = "Telegram returned invalid two-step verification parameters";
        return false;
    }
    std::vector<std::uint8_t> password_bytes(plain_password.begin(),
                                             plain_password.end());
    const std::vector<std::uint8_t> hash_input = join_bytes(
        password.salt1, password_bytes, password.salt1);
    Sha256Digest hash1{};
    if (!sha256_digest(hash_input.data(), hash_input.size(), hash1)) {
        error = "SHA-256 failed during two-step verification";
        return false;
    }
    const std::vector<std::uint8_t> hash2_input = join_bytes(
        password.salt2, std::vector<std::uint8_t>(hash1.begin(), hash1.end()),
        password.salt2);
    Sha256Digest hash2{};
    if (!sha256_digest(hash2_input.data(), hash2_input.size(), hash2)) {
        error = "SHA-256 failed during two-step verification";
        return false;
    }

    mbedtls_md_context_t md;
    mbedtls_md_init(&md);
    const mbedtls_md_info_t* sha512 = mbedtls_md_info_from_type(MBEDTLS_MD_SHA512);
    std::array<std::uint8_t, 64> pbkdf{};
    const int md_setup = sha512 == nullptr
                             ? -1
                             : mbedtls_md_setup(&md, sha512, 1);
    const int pbkdf_result =
        md_setup == 0
            ? mbedtls_pkcs5_pbkdf2_hmac(
                  &md, hash2.data(), hash2.size(), password.salt1.data(),
                  password.salt1.size(), 100000, pbkdf.size(), pbkdf.data())
            : -1;
    mbedtls_md_free(&md);
    if (pbkdf_result != 0) {
        error = "PBKDF2 failed during two-step verification";
        return false;
    }
    const std::vector<std::uint8_t> hash3_input = join_bytes(
        password.salt2, std::vector<std::uint8_t>(pbkdf.begin(), pbkdf.end()),
        password.salt2);
    Sha256Digest x_hash{};
    if (!sha256_digest(hash3_input.data(), hash3_input.size(), x_hash)) {
        error = "SHA-256 failed during two-step verification";
        return false;
    }

    std::vector<std::uint8_t> p_fixed;
    if (!write_mpi_fixed(prime, p_fixed, 256)) {
        error = "Could not serialize SRP prime";
        return false;
    }
    Mpi generator;
    if (mbedtls_mpi_lset(&generator.value, password.g) != 0) {
        error = "Telegram returned an invalid SRP generator";
        return false;
    }
    std::vector<std::uint8_t> g_fixed;
    if (!write_mpi_fixed(generator, g_fixed, 256)) {
        error = "Could not serialize SRP generator";
        return false;
    }
    const std::vector<std::uint8_t> kg_hash_input = join_bytes(p_fixed, g_fixed);
    Sha256Digest k_hash{};
    if (!sha256_digest(kg_hash_input.data(), kg_hash_input.size(), k_hash)) {
        error = "SHA-256 failed during two-step verification";
        return false;
    }

    Mpi x;
    Mpi k;
    Mpi gx;
    Mpi kgx;
    if (mbedtls_mpi_read_binary(&x.value, x_hash.data(), x_hash.size()) != 0 ||
        mbedtls_mpi_read_binary(&k.value, k_hash.data(), k_hash.size()) != 0 ||
        !exponentiate(gx, generator, x, prime) ||
        mbedtls_mpi_mul_mpi(&kgx.value, &k.value, &gx.value) != 0 ||
        mbedtls_mpi_mod_mpi(&kgx.value, &kgx.value, &prime.value) != 0) {
        error = "Could not calculate SRP verifier";
        return false;
    }
    Mpi a;
    Mpi A;
    if (!random_mpi(256, a) || !exponentiate(A, generator, a, prime) ||
        !is_safe_dh_value(A, prime)) {
        error = "Could not create SRP client value";
        return false;
    }
    std::vector<std::uint8_t> B_fixed;
    if (!write_mpi_fixed(B, B_fixed, 256) || !write_mpi_fixed(A, A_bytes, 256)) {
        error = "Could not serialize SRP values";
        return false;
    }
    const std::vector<std::uint8_t> u_input = join_bytes(A_bytes, B_fixed);
    Sha256Digest u_hash{};
    if (!sha256_digest(u_input.data(), u_input.size(), u_hash)) {
        error = "SHA-256 failed during two-step verification";
        return false;
    }
    Mpi u;
    if (mbedtls_mpi_read_binary(&u.value, u_hash.data(), u_hash.size()) != 0 ||
        mbedtls_mpi_cmp_int(&u.value, 0) == 0) {
        error = "Telegram returned an invalid SRP scrambling value";
        return false;
    }
    Mpi base;
    Mpi exponent;
    Mpi S;
    if (mbedtls_mpi_sub_mpi(&base.value, &B.value, &kgx.value) != 0) {
        error = "Could not calculate SRP base";
        return false;
    }
    if (base.value.s < 0 &&
        mbedtls_mpi_add_mpi(&base.value, &base.value, &prime.value) != 0) {
        error = "Could not normalize SRP base";
        return false;
    }
    if (!is_safe_dh_value(base, prime) ||
        mbedtls_mpi_mul_mpi(&exponent.value, &u.value, &x.value) != 0 ||
        mbedtls_mpi_add_mpi(&exponent.value, &exponent.value, &a.value) != 0 ||
        !exponentiate(S, base, exponent, prime)) {
        error = "Could not calculate SRP shared secret";
        return false;
    }
    std::vector<std::uint8_t> S_fixed;
    if (!write_mpi_fixed(S, S_fixed, 256)) {
        error = "Could not serialize SRP shared secret";
        return false;
    }
    Sha256Digest K{};
    if (!sha256_digest(S_fixed.data(), S_fixed.size(), K)) {
        error = "SHA-256 failed during two-step verification";
        return false;
    }
    Sha256Digest p_hash{};
    Sha256Digest g_hash{};
    if (!sha256_digest(p_fixed.data(), p_fixed.size(), p_hash) ||
        !sha256_digest(g_fixed.data(), g_fixed.size(), g_hash)) {
        error = "SHA-256 failed during two-step verification";
        return false;
    }
    std::vector<std::uint8_t> m_input;
    m_input.reserve(32 + 32 + 32 + A_bytes.size() + B_fixed.size() + K.size());
    for (std::size_t index = 0; index < p_hash.size(); ++index)
        m_input.push_back(p_hash[index] ^ g_hash[index]);
    Sha256Digest salt1_hash{};
    Sha256Digest salt2_hash{};
    if (!sha256_digest(password.salt1.data(), password.salt1.size(), salt1_hash) ||
        !sha256_digest(password.salt2.data(), password.salt2.size(), salt2_hash)) {
        error = "SHA-256 failed during two-step verification";
        return false;
    }
    m_input.insert(m_input.end(), salt1_hash.begin(), salt1_hash.end());
    m_input.insert(m_input.end(), salt2_hash.begin(), salt2_hash.end());
    m_input.insert(m_input.end(), A_bytes.begin(), A_bytes.end());
    m_input.insert(m_input.end(), B_fixed.begin(), B_fixed.end());
    m_input.insert(m_input.end(), K.begin(), K.end());
    Sha256Digest m1{};
    if (!sha256_digest(m_input.data(), m_input.size(), m1)) {
        error = "SHA-256 failed during two-step verification";
        return false;
    }
    M1_bytes.assign(m1.begin(), m1.end());
    return true;
}

#endif  // __3DS__ || TG3DS_CRYPTO_MBEDTLS

}  // namespace

// Telegram is given the number as digits only. The UI keeps the leading "+"
// for display, but official clients put the bare digits on the wire, and the
// code check compares the number literally: if auth.sendCode and auth.signIn
// disagree by even one character, every code comes back PHONE_CODE_INVALID.
// Normalising inside both request builders makes the two agree by
// construction rather than by the caller remembering.
std::string wire_phone(const std::string& phone) {
    std::string digits;
    for (const char character : phone) {
        if (character >= '0' && character <= '9') digits.push_back(character);
    }
    return digits;
}

std::vector<std::uint8_t> make_auth_send_code(const std::string& phone,
                                              std::int32_t api_id,
                                              const std::string& api_hash) {
    if (phone.empty() || api_id <= 0 || api_hash.empty()) return {};
    TlWriter writer;
    writer.put_u32(kAuthSendCode);
    writer.put_string(wire_phone(phone));
    writer.put_i32(api_id);
    writer.put_string(api_hash);
    writer.put_u32(kCodeSettings);
    writer.put_u32(0);  // no automatic calls/flash/fallbacks
    return writer.take();
}

std::vector<std::uint8_t> make_auth_sign_in(
    const std::string& phone, const std::string& phone_code_hash,
    const std::string& phone_code) {
    if (phone.empty() || phone_code_hash.empty() || phone_code.empty()) return {};
    TlWriter writer;
    writer.put_u32(kAuthSignIn);
    writer.put_u32(1U);  // phone_code is present
    writer.put_string(wire_phone(phone));
    writer.put_string(phone_code_hash);
    writer.put_string(phone_code);
    return writer.take();
}

std::vector<std::uint8_t> make_account_get_password() {
    TlWriter writer;
    writer.put_u32(kAccountGetPassword);
    return writer.take();
}

std::vector<std::uint8_t> make_auth_check_password(
    const AuthPassword& password, const std::string& plain_password,
    std::string& error) {
    error.clear();
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    std::vector<std::uint8_t> A;
    std::vector<std::uint8_t> M1;
    if (!compute_password_srp(password, plain_password, A, M1, error)) return {};
    TlWriter writer;
    writer.put_u32(kAuthCheckPassword);
    writer.put_u32(kInputCheckPasswordSrp);
    writer.put_i64(password.srp_id);
    writer.put_bytes(A);
    writer.put_bytes(M1);
    return writer.take();
#else
    (void)password;
    (void)plain_password;
    error = "two-step verification requires a 3DS build";
    return {};
#endif
}

std::vector<std::uint8_t> make_help_get_config() {
    TlWriter writer;
    writer.put_u32(kHelpGetConfig);
    return writer.take();
}

std::vector<std::uint8_t> make_auth_export_authorization(
    std::int32_t dc_id) {
    if (dc_id <= 0) return {};
    TlWriter writer;
    writer.put_u32(kAuthExportAuthorization);
    writer.put_i32(dc_id);
    return writer.take();
}

std::vector<std::uint8_t> make_auth_import_authorization(
    std::int64_t id, const std::vector<std::uint8_t>& bytes) {
    if (id <= 0 || bytes.empty() || bytes.size() > 4096) return {};
    TlWriter writer;
    writer.put_u32(kAuthImportAuthorization);
    writer.put_i64(id);
    writer.put_bytes(bytes);
    return writer.take();
}

std::vector<std::uint8_t> make_auth_export_login_token(
    std::int32_t api_id, const std::string& api_hash,
    const std::vector<std::int64_t>& except_user_ids) {
    if (api_id <= 0 || api_hash.empty() || except_user_ids.size() > 128) {
        return {};
    }
    TlWriter writer;
    writer.put_u32(kAuthExportLoginToken);
    writer.put_i32(api_id);
    writer.put_string(api_hash);
    writer.put_u32(kVector);
    writer.put_i32(static_cast<std::int32_t>(except_user_ids.size()));
    for (const std::int64_t user_id : except_user_ids) {
        writer.put_i64(user_id);
    }
    return writer.take();
}

std::vector<std::uint8_t> make_auth_import_login_token(
    const std::vector<std::uint8_t>& token) {
    if (token.empty() || token.size() > 256) return {};
    TlWriter writer;
    writer.put_u32(kAuthImportLoginToken);
    writer.put_bytes(token);
    return writer.take();
}

bool parse_auth_dc_options(const std::vector<std::uint8_t>& body,
                           std::vector<AuthDcOption>& options,
                           std::string& error) {
    options.clear();
    DcOptionsVisitor visitor;
    if (!walk_auth_object(body, tl_schema::type::Config, visitor, error)) {
        return false;
    }
    options = std::move(visitor.options);
    if (options.empty()) {
        error = "Telegram returned no usable data-center addresses";
        return false;
    }
    return true;
}

bool parse_auth_exported_authorization(
    const std::vector<std::uint8_t>& body,
    AuthExportedAuthorization& result, std::string& error) {
    result = {};
    error.clear();
    TlReader reader(body);
    std::uint32_t constructor = 0;
    if (!reader.get_u32(constructor) ||
        constructor != kAuthExportedAuthorization ||
        !reader.get_i64(result.id) || !reader.get_bytes(result.bytes) ||
        reader.remaining() != 0 || result.id <= 0 || result.bytes.empty() ||
        result.bytes.size() > 4096) {
        result = {};
        error = "Telegram returned invalid data-center authorization";
        return false;
    }
    return true;
}

bool parse_auth_login_token(const std::vector<std::uint8_t>& body,
                            AuthLoginToken& result, std::string& error) {
    result = {};
    LoginTokenVisitor visitor;
    if (!walk_auth_object(body, tl_schema::type::auth_LoginToken, visitor,
                          error)) {
        return false;
    }
    if (!visitor.saw_token) {
        error = "Telegram returned no QR login state";
        return false;
    }
    if (visitor.kind == AuthLoginTokenKind::Token &&
        (visitor.expires <= 0 || visitor.token.empty())) {
        error = "Telegram returned an invalid QR login token";
        return false;
    }
    if (visitor.kind == AuthLoginTokenKind::MigrateTo &&
        (visitor.dc_id <= 0 || visitor.token.empty())) {
        error = "Telegram returned an invalid QR data-center redirect";
        return false;
    }
    if (visitor.kind == AuthLoginTokenKind::Success && visitor.user_id <= 0) {
        error = "Telegram returned no authorized QR account";
        return false;
    }
    result.kind = visitor.kind;
    result.expires = visitor.expires;
    result.token = std::move(visitor.token);
    result.dc_id = visitor.dc_id;
    result.user_id = visitor.user_id;
    return true;
}

std::string auth_login_token_url(const std::vector<std::uint8_t>& token) {
    if (token.empty() || token.size() > 256) return {};
    constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string encoded;
    encoded.reserve((token.size() * 4U + 2U) / 3U);
    std::uint32_t accumulator = 0;
    int bits = 0;
    for (const std::uint8_t byte : token) {
        accumulator = (accumulator << 8U) | byte;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            encoded.push_back(alphabet[(accumulator >> bits) & 0x3fU]);
        }
    }
    if (bits != 0) {
        encoded.push_back(alphabet[(accumulator << (6 - bits)) & 0x3fU]);
    }
    return "tg://login?token=" + encoded;
}

bool parse_auth_sent_code(const std::vector<std::uint8_t>& body,
                          AuthSentCode& result, std::string& error) {
    result = {};
    AuthSentCodeVisitor visitor;
    if (!walk_auth_object(body, tl_schema::type::auth_SentCode, visitor, error)) {
        return false;
    }
    if (visitor.payment_required) {
        error = "Telegram requires a paid login code";
        return false;
    }
    if (!visitor.already_authorized &&
        (!visitor.saw_sent_code || visitor.phone_code_hash.empty())) {
        error = "Telegram returned no login code state";
        return false;
    }
    result.phone_code_hash = std::move(visitor.phone_code_hash);
    result.timeout = visitor.timeout;
    result.already_authorized = visitor.already_authorized;
    result.user_id = visitor.user_id;
    result.code_type = visitor.code_type;
    result.code_length = visitor.code_length;
    return true;
}

bool parse_auth_authorization(const std::vector<std::uint8_t>& body,
                              std::int64_t& user_id, std::string& error) {
    user_id = 0;
    AuthorizationVisitor visitor;
    if (!walk_auth_object(body, tl_schema::type::auth_Authorization, visitor,
                          error)) {
        return false;
    }
    if (visitor.sign_up_required) {
        error = "This phone number is not registered; sign-up is not implemented yet";
        return false;
    }
    if (!visitor.saw_authorization || visitor.user_id <= 0) {
        error = "Telegram returned no authorized user";
        return false;
    }
    user_id = visitor.user_id;
    return true;
}

bool parse_auth_password(const std::vector<std::uint8_t>& body,
                         AuthPassword& result, std::string& error) {
    result = {};
    PasswordVisitor visitor;
    if (!walk_auth_object(body, tl_schema::type::account_Password, visitor,
                          error)) {
        return false;
    }
    result.has_password = visitor.has_password;
    if (!result.has_password) return true;
    if (visitor.saw_unknown_kdf || !visitor.saw_supported_kdf ||
        visitor.srp_id == 0 || visitor.g < 2 || visitor.salt1.empty() ||
        visitor.salt2.empty() || visitor.prime.empty() || visitor.srp_b.empty()) {
        error = "Telegram returned an unsupported two-step verification algorithm";
        return false;
    }
    result.srp_id = visitor.srp_id;
    result.g = visitor.g;
    result.salt1 = std::move(visitor.salt1);
    result.salt2 = std::move(visitor.salt2);
    result.p = std::move(visitor.prime);
    result.srp_B = std::move(visitor.srp_b);
    return true;
}

bool create_auth_key(const std::string& address, std::uint16_t port,
                     std::int32_t dc_id, AuthKey& auth_key,
                     std::int64_t& time_offset, std::int64_t& server_salt,
                     std::string& error,
                     const std::atomic<bool>* cancelled) {
    auth_key = {};
    time_offset = 0;
    server_salt = 0;
    error.clear();
#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
    if (address.empty() || port == 0 || dc_id <= 0) {
        error = "Telegram auth endpoint is invalid";
        return false;
    }
    return do_auth_key_exchange(address, port, dc_id, auth_key, time_offset,
                                server_salt, error, cancelled);
#else
    (void)address;
    (void)port;
    (void)dc_id;
    (void)cancelled;
    error = "native auth key exchange requires a 3DS build";
    return false;
#endif
}

}  // namespace tg3ds::mtproto
