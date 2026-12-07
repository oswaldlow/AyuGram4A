#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "tg3ds/mtproto/crypto.hpp"

namespace tg3ds::mtproto {

struct AuthSentCode {
    std::string phone_code_hash;
    std::int32_t timeout = 0;
    bool already_authorized = false;
    // `auth.sentCodeSuccess` can arrive when the account is already
    // authorized on this auth key. Keep the nested user id so the controller
    // can commit the same normal session store without asking for a code.
    std::int64_t user_id = 0;
    // Which code type Telegram chose and how many digits it expects. Kept for
    // diagnostics: a rejected code is far easier to explain when the log says
    // the server wanted a different length than the user could type.
    std::uint32_t code_type = 0;
    std::int32_t code_length = 0;
};

struct AuthPassword {
    bool has_password = false;
    std::int64_t srp_id = 0;
    std::int32_t g = 0;
    std::vector<std::uint8_t> salt1;
    std::vector<std::uint8_t> salt2;
    std::vector<std::uint8_t> p;
    std::vector<std::uint8_t> srp_B;
};

struct AuthDcOption {
    std::int32_t dc_id = 0;
    std::string address;
    std::uint16_t port = 0;
    bool ipv6 = false;
    bool media_only = false;
    bool tcpo_only = false;
    bool cdn = false;
    bool has_secret = false;
};

struct AuthExportedAuthorization {
    std::int64_t id = 0;
    std::vector<std::uint8_t> bytes;
};

enum class AuthLoginTokenKind {
    Token,
    MigrateTo,
    Success,
};

struct AuthLoginToken {
    AuthLoginTokenKind kind = AuthLoginTokenKind::Token;
    std::int32_t expires = 0;
    std::vector<std::uint8_t> token;
    std::int32_t dc_id = 0;
    std::int64_t user_id = 0;
};

// Performs the unencrypted MTProto authorization-key exchange. The returned
// key is ready for Connection and is never written to a temporary bootstrap
// file; the controller commits it to the normal account store only after
// Telegram accepts the phone/code flow.
bool create_auth_key(const std::string& address, std::uint16_t port,
                     std::int32_t dc_id, AuthKey& auth_key,
                     std::int64_t& time_offset, std::int64_t& server_salt,
                     std::string& error,
                     const std::atomic<bool>* cancelled = nullptr);

std::vector<std::uint8_t> make_auth_send_code(const std::string& phone,
                                              std::int32_t api_id,
                                              const std::string& api_hash);
std::vector<std::uint8_t> make_auth_sign_in(
    const std::string& phone, const std::string& phone_code_hash,
    const std::string& phone_code);
std::vector<std::uint8_t> make_account_get_password();
std::vector<std::uint8_t> make_auth_check_password(
    const AuthPassword& password, const std::string& plain_password,
    std::string& error);
std::vector<std::uint8_t> make_help_get_config();
std::vector<std::uint8_t> make_auth_export_authorization(std::int32_t dc_id);
std::vector<std::uint8_t> make_auth_import_authorization(
    std::int64_t id, const std::vector<std::uint8_t>& bytes);
std::vector<std::uint8_t> make_auth_export_login_token(
    std::int32_t api_id, const std::string& api_hash,
    const std::vector<std::int64_t>& except_user_ids = {});
std::vector<std::uint8_t> make_auth_import_login_token(
    const std::vector<std::uint8_t>& token);

bool parse_auth_dc_options(const std::vector<std::uint8_t>& body,
                           std::vector<AuthDcOption>& options,
                           std::string& error);
bool parse_auth_exported_authorization(
    const std::vector<std::uint8_t>& body,
    AuthExportedAuthorization& result, std::string& error);
bool parse_auth_login_token(const std::vector<std::uint8_t>& body,
                            AuthLoginToken& result, std::string& error);
std::string auth_login_token_url(const std::vector<std::uint8_t>& token);

bool parse_auth_sent_code(const std::vector<std::uint8_t>& body,
                          AuthSentCode& result, std::string& error);
bool parse_auth_authorization(const std::vector<std::uint8_t>& body,
                              std::int64_t& user_id, std::string& error);
bool parse_auth_password(const std::vector<std::uint8_t>& body,
                         AuthPassword& result, std::string& error);

}  // namespace tg3ds::mtproto
