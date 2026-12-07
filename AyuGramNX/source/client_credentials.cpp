#include "tg3ds/client_credentials.hpp"

namespace tg3ds::client_config {
namespace {

// Held for the life of the process. One application, one set of credentials;
// switching accounts rebuilds the controller but not these.
bool g_override = false;
std::int32_t g_id = 0;
std::string g_hash;

// Telegram's api_hash is thirty-two hex characters. Checking the length is what
// every call site already did; checking the alphabet as well costs nothing and
// turns "the file has a stray line" into a clean refusal rather than a failed
// handshake nobody can interpret.
bool hash_well_formed(const std::string& hash) {
    if (hash.size() != 32) return false;
    for (const char ch : hash) {
        const bool digit = ch >= '0' && ch <= '9';
        const bool lower = ch >= 'a' && ch <= 'f';
        const bool upper = ch >= 'A' && ch <= 'F';
        if (!digit && !lower && !upper) return false;
    }
    return true;
}

std::string trim(std::string value) {
    const auto loose = [](char c) {
        return c == ' ' || c == '\t' || c == '"' || c == '\'';
    };
    while (!value.empty() && loose(value.front())) value.erase(0, 1);
    while (!value.empty() && loose(value.back())) value.pop_back();
    return value;
}

// Digits only, and never through stoi: a value of "abc" has to be a refusal,
// not an exception thrown inside startup.
bool parse_id(const std::string& value, std::int32_t& out) {
    if (value.empty()) return false;
    std::int64_t parsed = 0;
    for (const char digit : value) {
        if (digit < '0' || digit > '9') return false;
        parsed = parsed * 10 + (digit - '0');
        if (parsed > 0x7FFFFFFF) return false;
    }
    if (parsed <= 0) return false;
    out = static_cast<std::int32_t>(parsed);
    return true;
}

}  // namespace

void parse_credentials(const std::string& text, std::int32_t& id,
                       std::string& hash) {
    std::string line;
    for (std::size_t at = 0; at <= text.size(); ++at) {
        const char ch = at < text.size() ? text[at] : '\n';
        if (ch != '\n') {
            if (ch != '\r') line.push_back(ch);
            continue;
        }
        // A UTF-8 BOM in front of the first key, which Notepad adds without
        // asking and which would otherwise stop "api_id" from matching.
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) {
            line.erase(0, 3);
        }
        const std::string stripped = trim(line);
        line.clear();
        if (stripped.empty() || stripped[0] == '#' || stripped[0] == ';') {
            continue;
        }
        std::size_t split = stripped.find('=');
        if (split == std::string::npos) split = stripped.find(':');
        if (split == std::string::npos) continue;

        std::string key = trim(stripped.substr(0, split));
        for (char& letter : key) {
            if (letter >= 'A' && letter <= 'Z') letter += 'a' - 'A';
        }
        const std::string value = trim(stripped.substr(split + 1));
        if (key == "api_id" || key == "id") {
            (void)parse_id(value, id);
        } else if (key == "api_hash" || key == "hash") {
            hash = value;
        }
    }
}

bool set_runtime_credentials(std::int32_t id, const std::string& hash) {
    if (id <= 0 || !hash_well_formed(hash)) return false;
    g_id = id;
    g_hash = hash;
    g_override = true;
    return true;
}

void clear_runtime_credentials() {
    g_override = false;
    g_id = 0;
    g_hash.clear();
}

std::int32_t api_id() { return g_override ? g_id : kApiId; }

const char* api_hash() {
    if (g_override) return g_hash.c_str();
    return kApiHash != nullptr ? kApiHash : "";
}

bool credentials_configured() {
    const char* hash = api_hash();
    return api_id() > 0 && hash != nullptr && std::string(hash).size() == 32;
}

}  // namespace tg3ds::client_config
