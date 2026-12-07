#include "tg3ds/platform/proxy.hpp"

#include "proxy_transport.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <utility>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#if defined(__3DS__) || defined(TG3DS_CRYPTO_MBEDTLS)
#define TG3DS_PROXY_MBEDTLS 1
#include <mbedtls/aes.h>
#include <mbedtls/bignum.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#else
#define TG3DS_PROXY_MBEDTLS 0
#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#endif

namespace tg3ds::platform {

// ───────────────────────────── configuration ──────────────────────────────

namespace {

std::mutex& proxy_mutex() {
    static std::mutex mutex;
    return mutex;
}

ProxyConfig& proxy_storage() {
    static ProxyConfig config;
    return config;
}

std::string lower(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

std::string trim(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool hex_decode(const std::string& text, std::vector<std::uint8_t>& out) {
    out.clear();
    if (text.size() % 2 != 0) return false;
    out.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int hi = hex_value(text[i]);
        const int lo = hex_value(text[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

std::string hex_encode(const std::uint8_t* data, std::size_t size) {
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        out.push_back(kDigits[data[i] >> 4]);
        out.push_back(kDigits[data[i] & 15]);
    }
    return out;
}

// Accepts both the standard and the URL-safe alphabet, padding optional.
bool base64_decode_any(const std::string& text, std::vector<std::uint8_t>& out) {
    out.clear();
    std::uint32_t accumulator = 0;
    int bits = 0;
    std::size_t padding = 0;
    for (const char c : text) {
        int value = -1;
        if (c >= 'A' && c <= 'Z') value = c - 'A';
        else if (c >= 'a' && c <= 'z') value = c - 'a' + 26;
        else if (c >= '0' && c <= '9') value = c - '0' + 52;
        else if (c == '+' || c == '-') value = 62;
        else if (c == '/' || c == '_') value = 63;
        else if (c == '=') { ++padding; continue; }
        else return false;
        if (padding != 0) return false;
        accumulator = (accumulator << 6) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((accumulator >> bits) & 0xff));
        }
    }
    // Leftover bits must be a proper tail (2 or 4 bits), never a full sextet.
    return bits != 6 && !out.empty();
}

std::string base64_encode(const std::string& input) {
    static const char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    std::size_t i = 0;
    while (i + 2 < input.size()) {
        const std::uint32_t v = (static_cast<std::uint8_t>(input[i]) << 16) |
                                (static_cast<std::uint8_t>(input[i + 1]) << 8) |
                                static_cast<std::uint8_t>(input[i + 2]);
        out.push_back(kAlphabet[(v >> 18) & 63]);
        out.push_back(kAlphabet[(v >> 12) & 63]);
        out.push_back(kAlphabet[(v >> 6) & 63]);
        out.push_back(kAlphabet[v & 63]);
        i += 3;
    }
    if (i < input.size()) {
        std::uint32_t v = static_cast<std::uint8_t>(input[i]) << 16;
        const bool two = i + 1 < input.size();
        if (two) v |= static_cast<std::uint8_t>(input[i + 1]) << 8;
        out.push_back(kAlphabet[(v >> 18) & 63]);
        out.push_back(kAlphabet[(v >> 12) & 63]);
        out.push_back(two ? kAlphabet[(v >> 6) & 63] : '=');
        out.push_back('=');
    }
    return out;
}

std::string url_decode(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '%' && i + 2 < text.size()) {
            const int hi = hex_value(text[i + 1]);
            const int lo = hex_value(text[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(c == '+' ? ' ' : c);
    }
    return out;
}

std::string url_encode(const std::string& text) {
    static const char kDigits[] = "0123456789ABCDEF";
    std::string out;
    for (const char ch : text) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kDigits[c >> 4]);
            out.push_back(kDigits[c & 15]);
        }
    }
    return out;
}

bool parse_port(const std::string& text, std::uint16_t& port) {
    const std::string value = trim(text);
    if (value.empty() || value.size() > 5) return false;
    unsigned long parsed = 0;
    for (const char c : value) {
        if (c < '0' || c > '9') return false;
        parsed = parsed * 10 + static_cast<unsigned long>(c - '0');
    }
    if (parsed == 0 || parsed > 65535) return false;
    port = static_cast<std::uint16_t>(parsed);
    return true;
}

bool valid_host(const std::string& host) {
    if (host.empty() || host.size() > 253) return false;
    for (const char ch : host) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (!(std::isalnum(c) || c == '-' || c == '.' || c == '_')) return false;
    }
    return true;
}

std::map<std::string, std::string> parse_query(const std::string& query) {
    std::map<std::string, std::string> params;
    std::size_t start = 0;
    while (start <= query.size()) {
        std::size_t end = query.find('&', start);
        if (end == std::string::npos) end = query.size();
        const std::string pair = query.substr(start, end - start);
        if (!pair.empty()) {
            const std::size_t eq = pair.find('=');
            const std::string key = lower(url_decode(pair.substr(0, eq)));
            const std::string value =
                eq == std::string::npos ? std::string() : url_decode(pair.substr(eq + 1));
            if (params.find(key) == params.end()) params[key] = value;
        }
        start = end + 1;
    }
    return params;
}

// Validates and canonicalises a secret to lowercase hex.
bool normalize_secret(const std::string& text, std::string& hex, std::string& error) {
    MtProtoSecret decoded;
    if (!decode_mtproto_secret(text, decoded, error)) return false;
    std::vector<std::uint8_t> raw;
    if (decoded.kind == MtProtoSecret::Kind::Padded) raw.push_back(0xdd);
    if (decoded.kind == MtProtoSecret::Kind::FakeTls) raw.push_back(0xee);
    raw.insert(raw.end(), decoded.key, decoded.key + 16);
    raw.insert(raw.end(), decoded.domain.begin(), decoded.domain.end());
    hex = hex_encode(raw.data(), raw.size());
    return true;
}

bool finish_config(ProxyConfig& config, std::string& error) {
    config.host = trim(config.host);
    if (!config.host.empty() && config.host.front() == '[') {
        error = "IPv6 proxies are not supported";
        return false;
    }
    if (!valid_host(config.host)) {
        error = "Proxy server address is invalid";
        return false;
    }
    if (config.port == 0) {
        error = "Proxy port is invalid";
        return false;
    }
    if (config.type == ProxyType::MtProto) {
        std::string hex;
        if (!normalize_secret(config.secret, hex, error)) return false;
        config.secret = hex;
        config.username.clear();
        config.password.clear();
    } else {
        config.secret.clear();
        if (config.username.size() > 255 || config.password.size() > 255) {
            error = "Proxy credentials are too long";
            return false;
        }
    }
    return true;
}

const char* type_name(ProxyType type) {
    switch (type) {
        case ProxyType::Socks5: return "socks5";
        case ProxyType::Http: return "http";
        case ProxyType::MtProto: return "mtproto";
        case ProxyType::None: break;
    }
    return "none";
}

bool type_from_name(const std::string& name, ProxyType& type) {
    const std::string value = lower(trim(name));
    if (value == "none" || value.empty() || value == "off" || value == "direct") {
        type = ProxyType::None;
    } else if (value == "socks5" || value == "socks" || value == "socks5h") {
        type = ProxyType::Socks5;
    } else if (value == "http" || value == "https" || value == "connect") {
        type = ProxyType::Http;
    } else if (value == "mtproto" || value == "mtproxy" || value == "mtp") {
        type = ProxyType::MtProto;
    } else {
        return false;
    }
    return true;
}

}  // namespace

void set_proxy(const ProxyConfig& config) {
    std::lock_guard<std::mutex> lock(proxy_mutex());
    proxy_storage() = config;
}

ProxyConfig current_proxy() {
    std::lock_guard<std::mutex> lock(proxy_mutex());
    return proxy_storage();
}

bool parse_proxy_link(const std::string& link, ProxyConfig& out, std::string& error) {
    error.clear();
    std::string text = trim(link);
    if (text.empty()) {
        error = "Proxy link is empty";
        return false;
    }
    ProxyConfig config;
    std::string lowered = lower(text);

    auto strip_prefix = [&](const char* prefix) {
        const std::size_t length = std::strlen(prefix);
        if (lowered.compare(0, length, prefix) == 0) {
            text = text.substr(length);
            lowered = lowered.substr(length);
            return true;
        }
        return false;
    };

    // tg://proxy, tg://socks, [https://][www.]t.me/proxy, telegram.me/...
    bool telegram_link = false;
    if (strip_prefix("tg://") || strip_prefix("tg:")) {
        telegram_link = true;
    } else {
        std::string probe = lowered;
        std::size_t skip = 0;
        if (probe.compare(0, 8, "https://") == 0) skip = 8;
        else if (probe.compare(0, 7, "http://") == 0) skip = 7;
        const std::string rest = probe.substr(skip);
        for (const char* host : {"t.me/", "www.t.me/", "telegram.me/", "www.telegram.me/",
                                 "telegram.dog/", "www.telegram.dog/"}) {
            if (rest.compare(0, std::strlen(host), host) == 0) {
                text = text.substr(skip + std::strlen(host));
                lowered = lowered.substr(skip + std::strlen(host));
                telegram_link = true;
                break;
            }
        }
    }

    if (telegram_link) {
        const std::size_t question = text.find('?');
        std::string path = lower(text.substr(0, question));
        while (!path.empty() && path.back() == '/') path.pop_back();
        const std::string query =
            question == std::string::npos ? std::string() : text.substr(question + 1);
        std::map<std::string, std::string> params = parse_query(query);
        if (path == "proxy") {
            config.type = ProxyType::MtProto;
            config.secret = trim(params["secret"]);
            if (config.secret.empty()) {
                error = "MTProto proxy link has no secret";
                return false;
            }
        } else if (path == "socks") {
            config.type = ProxyType::Socks5;
            config.username = params.count("user") ? params["user"] : params["username"];
            config.password = params.count("pass") ? params["pass"] : params["password"];
        } else if (path == "http") {
            config.type = ProxyType::Http;
            config.username = params.count("user") ? params["user"] : params["username"];
            config.password = params.count("pass") ? params["pass"] : params["password"];
        } else {
            error = "Not a Telegram proxy link";
            return false;
        }
        config.host = params["server"];
        if (!parse_port(params["port"], config.port)) {
            error = "Proxy port is invalid";
            return false;
        }
        if (!finish_config(config, error)) return false;
        out = config;
        return true;
    }

    // scheme://[user[:pass]@]host:port[/]
    std::string scheme;
    const std::size_t scheme_end = lowered.find("://");
    if (scheme_end != std::string::npos) {
        scheme = lowered.substr(0, scheme_end);
        text = text.substr(scheme_end + 3);
    }
    if (scheme == "socks5" || scheme == "socks5h" || scheme == "socks") {
        config.type = ProxyType::Socks5;
    } else if (scheme == "http" || scheme == "https") {
        config.type = ProxyType::Http;
    } else if (scheme.empty()) {
        error = "Unrecognised proxy link";
        return false;
    } else {
        error = "Unsupported proxy scheme: " + scheme;
        return false;
    }
    const std::size_t path_start = text.find_first_of("/?#");
    if (path_start != std::string::npos) text = text.substr(0, path_start);
    const std::size_t at = text.rfind('@');
    if (at != std::string::npos) {
        const std::string credentials = text.substr(0, at);
        text = text.substr(at + 1);
        const std::size_t colon = credentials.find(':');
        config.username = url_decode(credentials.substr(0, colon));
        if (colon != std::string::npos) {
            config.password = url_decode(credentials.substr(colon + 1));
        }
    }
    const std::size_t colon = text.rfind(':');
    if (colon == std::string::npos) {
        if (config.type == ProxyType::Http) {
            config.port = scheme == "https" ? 443 : 80;
        } else {
            config.port = 1080;
        }
        config.host = text;
    } else {
        config.host = text.substr(0, colon);
        if (!parse_port(text.substr(colon + 1), config.port)) {
            error = "Proxy port is invalid";
            return false;
        }
    }
    if (!finish_config(config, error)) return false;
    out = config;
    return true;
}

std::string proxy_to_link(const ProxyConfig& config) {
    const std::string port = std::to_string(config.port);
    switch (config.type) {
        case ProxyType::MtProto: {
            std::string secret = config.secret;
            std::string hex;
            std::string ignored;
            if (normalize_secret(secret, hex, ignored)) secret = hex;
            return "tg://proxy?server=" + url_encode(config.host) + "&port=" + port +
                   "&secret=" + url_encode(secret);
        }
        case ProxyType::Socks5: {
            std::string link = "tg://socks?server=" + url_encode(config.host) + "&port=" + port;
            if (!config.username.empty() || !config.password.empty()) {
                link += "&user=" + url_encode(config.username) +
                        "&pass=" + url_encode(config.password);
            }
            return link;
        }
        case ProxyType::Http: {
            std::string link = "http://";
            if (!config.username.empty() || !config.password.empty()) {
                link += url_encode(config.username) + ":" + url_encode(config.password) + "@";
            }
            return link + config.host + ":" + port;
        }
        case ProxyType::None:
            break;
    }
    return std::string();
}

bool load_proxy_file(const std::string& path, ProxyConfig& out) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    ProxyConfig config;
    bool any = false;
    bool explicit_type = false;
    std::string line;
    std::size_t lines = 0;
    while (std::getline(input, line) && ++lines < 256) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // Tolerate a UTF-8 BOM on the first line.
        if (lines == 1 && line.size() >= 3 &&
            static_cast<unsigned char>(line[0]) == 0xEF &&
            static_cast<unsigned char>(line[1]) == 0xBB &&
            static_cast<unsigned char>(line[2]) == 0xBF) {
            line = line.substr(3);
        }
        const std::string stripped = trim(line);
        if (stripped.empty() || stripped[0] == '#' || stripped[0] == ';') continue;
        const std::size_t eq = stripped.find('=');
        const std::string key = eq == std::string::npos ? std::string()
                                                        : lower(trim(stripped.substr(0, eq)));
        const bool is_key = key == "type" || key == "host" || key == "server" ||
                            key == "port" || key == "username" || key == "user" ||
                            key == "password" || key == "pass" || key == "secret" ||
                            key == "link";
        if (!is_key) {
            // A bare link on its own line.
            ProxyConfig parsed;
            std::string error;
            if (parse_proxy_link(stripped, parsed, error)) {
                config = parsed;
                any = explicit_type = true;
            }
            continue;
        }
        const std::string value = trim(stripped.substr(eq + 1));
        if (key == "type") {
            ProxyType type;
            if (type_from_name(value, type)) {
                config.type = type;
                explicit_type = true;
            }
        } else if (key == "host" || key == "server") {
            config.host = value;
        } else if (key == "port") {
            std::uint16_t port = 0;
            if (parse_port(value, port)) config.port = port;
        } else if (key == "username" || key == "user") {
            config.username = value;
        } else if (key == "password" || key == "pass") {
            config.password = value;
        } else if (key == "secret") {
            config.secret = value;
        } else if (key == "link") {
            ProxyConfig parsed;
            std::string error;
            if (parse_proxy_link(value, parsed, error)) {
                config = parsed;
                explicit_type = true;
            }
        }
        any = true;
    }
    if (!any) return false;
    if (!explicit_type && !config.secret.empty()) config.type = ProxyType::MtProto;
    if (config.type == ProxyType::MtProto) {
        std::string hex;
        std::string error;
        if (normalize_secret(config.secret, hex, error)) config.secret = hex;
    }
    out = config;
    return true;
}

bool save_proxy_file(const std::string& path, const ProxyConfig& config) {
    std::ostringstream body;
    body << "# Sporegram proxy settings\n";
    body << "type=" << type_name(config.type) << "\n";
    body << "host=" << config.host << "\n";
    body << "port=" << config.port << "\n";
    if (config.type == ProxyType::MtProto) {
        body << "secret=" << config.secret << "\n";
    } else {
        body << "username=" << config.username << "\n";
        body << "password=" << config.password << "\n";
    }
    const std::string data = body.str();
    const std::string temporary = path + ".tmp";
    {
        std::FILE* file = std::fopen(temporary.c_str(), "wb");
        if (file == nullptr) return false;
        const bool written =
            std::fwrite(data.data(), 1, data.size(), file) == data.size();
        const bool flushed = std::fflush(file) == 0;
        const bool closed = std::fclose(file) == 0;
        if (!written || !flushed || !closed) {
            std::remove(temporary.c_str());
            return false;
        }
    }
    if (std::rename(temporary.c_str(), path.c_str()) != 0) {
#ifdef __SWITCH__
        // The Switch SD filesystem refuses to rename over an existing file.
        std::remove(path.c_str());
        if (std::rename(temporary.c_str(), path.c_str()) == 0) return true;
#endif
        std::remove(temporary.c_str());
        return false;
    }
    return true;
}

std::string proxy_summary(const ProxyConfig& config) {
    if (!config.enabled()) return "Direct connection";
    std::string kind;
    switch (config.type) {
        case ProxyType::Socks5: kind = "SOCKS5"; break;
        case ProxyType::Http: kind = "HTTP"; break;
        case ProxyType::MtProto: {
            kind = "MTProto";
            MtProtoSecret secret;
            std::string error;
            if (decode_mtproto_secret(config.secret, secret, error)) {
                if (secret.kind == MtProtoSecret::Kind::FakeTls) kind = "MTProto TLS";
                else if (secret.kind == MtProtoSecret::Kind::Padded) kind = "MTProto dd";
            }
            break;
        }
        case ProxyType::None: break;
    }
    return kind + " \xC2\xB7 " + config.host + ":" + std::to_string(config.port);
}

bool decode_mtproto_secret(const std::string& input, MtProtoSecret& out, std::string& error) {
    const std::string text = trim(input);
    std::vector<std::uint8_t> raw;
    if (text.empty()) {
        error = "MTProto secret is empty";
        return false;
    }
    if (!hex_decode(text, raw) && !base64_decode_any(text, raw)) {
        error = "MTProto secret is not hex or base64";
        return false;
    }
    MtProtoSecret secret;
    if (raw.size() == 16) {
        secret.kind = MtProtoSecret::Kind::Plain;
        std::memcpy(secret.key, raw.data(), 16);
    } else if (raw.size() == 17 && raw[0] == 0xdd) {
        secret.kind = MtProtoSecret::Kind::Padded;
        std::memcpy(secret.key, raw.data() + 1, 16);
    } else if (raw.size() >= 18 && raw[0] == 0xee) {
        secret.kind = MtProtoSecret::Kind::FakeTls;
        std::memcpy(secret.key, raw.data() + 1, 16);
        // tdlib's ProxySecret::MAX_DOMAIN_LENGTH.
        const std::size_t domain_size = std::min<std::size_t>(raw.size() - 17, 182);
        secret.domain.assign(reinterpret_cast<const char*>(raw.data() + 17), domain_size);
        for (const char c : secret.domain) {
            if (static_cast<unsigned char>(c) < 0x21 || static_cast<unsigned char>(c) > 0x7e) {
                error = "MTProto fake-TLS domain is invalid";
                return false;
            }
        }
    } else {
        error = raw.size() < 16 ? "MTProto secret is too short"
                                : "Unsupported MTProto secret";
        return false;
    }
    out = secret;
    return true;
}

bool resolve_proxy_ipv4(const std::string& host, std::uint32_t& address, std::string& error) {
    in_addr literal{};
    if (inet_pton(AF_INET, host.c_str(), &literal) == 1) {
        address = literal.s_addr;
        return true;
    }
    struct Entry {
        std::uint32_t address = 0;
        std::chrono::steady_clock::time_point when;
    };
    static std::mutex cache_mutex;
    static std::map<std::string, Entry> cache;
    constexpr auto kFresh = std::chrono::minutes(10);
    const auto now = std::chrono::steady_clock::now();
    const std::string key = lower(host);
    Entry stale;
    bool have_stale = false;
    {
        std::lock_guard<std::mutex> lock(cache_mutex);
        const auto found = cache.find(key);
        if (found != cache.end()) {
            if (now - found->second.when < kFresh) {
                address = found->second.address;
                return true;
            }
            stale = found->second;
            have_stale = true;
        }
    }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const int status = getaddrinfo(host.c_str(), nullptr, &hints, &result);
    if (status != 0 || result == nullptr) {
        if (result != nullptr) freeaddrinfo(result);
        if (have_stale) {
            address = stale.address;
            return true;
        }
        error = "Could not resolve proxy host " + host;
        return false;
    }
    std::uint32_t resolved = 0;
    for (addrinfo* item = result; item != nullptr; item = item->ai_next) {
        if (item->ai_family == AF_INET && item->ai_addr != nullptr) {
            resolved = reinterpret_cast<sockaddr_in*>(item->ai_addr)->sin_addr.s_addr;
            break;
        }
    }
    freeaddrinfo(result);
    if (resolved == 0) {
        if (have_stale) {
            address = stale.address;
            return true;
        }
        error = "Proxy host " + host + " has no IPv4 address";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(cache_mutex);
        cache[key] = Entry{resolved, now};
    }
    address = resolved;
    return true;
}

// ───────────────────────────── crypto primitives ──────────────────────────

namespace {

using Bytes = std::vector<std::uint8_t>;

bool sha256(const std::uint8_t* data, std::size_t size, std::uint8_t out[32]) {
#if TG3DS_PROXY_MBEDTLS
    return mbedtls_sha256_ret(data, size, out, 0) == 0;
#else
    return CC_SHA256(data, static_cast<CC_LONG>(size), out) != nullptr;
#endif
}

bool hmac_sha256(const std::uint8_t* key, std::size_t key_size,
                 const std::uint8_t* data, std::size_t size, std::uint8_t out[32]) {
#if TG3DS_PROXY_MBEDTLS
    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return info != nullptr && mbedtls_md_hmac(info, key, key_size, data, size, out) == 0;
#else
    CCHmac(kCCHmacAlgSHA256, key, key_size, data, size, out);
    return true;
#endif
}

// AES-256-CTR with a 128-bit big-endian counter, as obfuscated2 uses.
class AesCtr {
public:
    AesCtr() = default;
    AesCtr(const AesCtr&) = delete;
    AesCtr& operator=(const AesCtr&) = delete;
    ~AesCtr() {
#if TG3DS_PROXY_MBEDTLS
        if (ready_) mbedtls_aes_free(&context_);
#else
        if (cryptor_ != nullptr) CCCryptorRelease(cryptor_);
#endif
    }

    bool init(const std::uint8_t key[32], const std::uint8_t iv[16]) {
#if TG3DS_PROXY_MBEDTLS
        mbedtls_aes_init(&context_);
        ready_ = true;
        if (mbedtls_aes_setkey_enc(&context_, key, 256) != 0) return false;
        std::memcpy(counter_, iv, 16);
        std::memset(stream_, 0, sizeof(stream_));
        offset_ = 0;
        return true;
#else
        return CCCryptorCreateWithMode(kCCEncrypt, kCCModeCTR, kCCAlgorithmAES,
                                       ccNoPadding, iv, key, 32, nullptr, 0, 0,
                                       kCCModeOptionCTR_BE, &cryptor_) == kCCSuccess;
#endif
    }

    bool apply(std::uint8_t* data, std::size_t size) {
        if (size == 0) return true;
#if TG3DS_PROXY_MBEDTLS
        return mbedtls_aes_crypt_ctr(&context_, size, &offset_, counter_, stream_,
                                     data, data) == 0;
#else
        std::size_t moved = 0;
        return CCCryptorUpdate(cryptor_, data, size, data, size, &moved) == kCCSuccess &&
               moved == size;
#endif
    }

private:
#if TG3DS_PROXY_MBEDTLS
    mbedtls_aes_context context_{};
    bool ready_ = false;
    unsigned char counter_[16]{};
    unsigned char stream_[16]{};
    std::size_t offset_ = 0;
#else
    CCCryptorRef cryptor_ = nullptr;
#endif
};

#if TG3DS_PROXY_MBEDTLS
int proxy_rng(void*, unsigned char* output, std::size_t size) {
    return secure_random(output, size) ? 0 : -1;
}
#endif

// A genuine X25519 public key, so the hello survives a validating middlebox.
bool x25519_public_key(std::uint8_t out[32]) {
#if TG3DS_PROXY_MBEDTLS
    mbedtls_ecp_group group;
    mbedtls_mpi secret;
    mbedtls_ecp_point point;
    mbedtls_ecp_group_init(&group);
    mbedtls_mpi_init(&secret);
    mbedtls_ecp_point_init(&point);
    const bool ok =
        mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_CURVE25519) == 0 &&
        mbedtls_ecp_gen_keypair(&group, &secret, &point, proxy_rng, nullptr) == 0 &&
        mbedtls_mpi_write_binary_le(&point.X, out, 32) == 0;
    mbedtls_ecp_point_free(&point);
    mbedtls_mpi_free(&secret);
    mbedtls_ecp_group_free(&group);
    if (ok) return true;
#endif
    if (!secure_random(out, 32)) return false;
    out[31] &= 0x7f;
    return true;
}

std::uint32_t read_le32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

void write_le32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v);
    p[1] = static_cast<std::uint8_t>(v >> 8);
    p[2] = static_cast<std::uint8_t>(v >> 16);
    p[3] = static_cast<std::uint8_t>(v >> 24);
}

// ─────────────────────────── fake-TLS ClientHello ─────────────────────────
//
// Follows tdlib's default (non-Apple) TlsHello template minus the ML-KEM and
// ECH extensions, which a proxy never inspects and which would only add 1.4 KB
// to every connect. Layout, GREASE handling, padding to 517 bytes and the
// HMAC-in-random scheme match td/mtproto/TlsInit.cpp.

class HelloBuilder {
public:
    void str(const char* data, std::size_t size) {
        out_.insert(out_.end(), data, data + size);
    }
    template <std::size_t N>
    void lit(const char (&data)[N]) { str(data, N - 1); }
    void bytes(const std::uint8_t* data, std::size_t size) {
        out_.insert(out_.end(), data, data + size);
    }
    void zero(std::size_t size) { out_.insert(out_.end(), size, 0); }
    void random(std::size_t size) {
        const std::size_t at = out_.size();
        out_.resize(at + size);
        (void)secure_random(out_.data() + at, size);
    }
    void grease(std::uint8_t value) {
        out_.push_back(value);
        out_.push_back(value);
    }
    void begin() {
        scopes_.push_back(out_.size());
        out_.push_back(0);
        out_.push_back(0);
    }
    void end() {
        const std::size_t at = scopes_.back();
        scopes_.pop_back();
        const std::size_t size = out_.size() - at - 2;
        out_[at] = static_cast<std::uint8_t>(size >> 8);
        out_[at + 1] = static_cast<std::uint8_t>(size);
    }
    std::size_t size() const { return out_.size(); }
    Bytes take() { return std::move(out_); }

private:
    Bytes out_;
    std::vector<std::size_t> scopes_;
};

Bytes build_client_hello(const MtProtoSecret& secret) {
    std::uint8_t grease[7];
    (void)secure_random(grease, sizeof(grease));
    for (auto& g : grease) g = static_cast<std::uint8_t>((g & 0xF0) + 0x0A);
    for (std::size_t i = 1; i < sizeof(grease); i += 2) {
        if (grease[i] == grease[i - 1]) grease[i] ^= 0x10;
    }
    std::uint8_t key[32];
    (void)x25519_public_key(key);

    // Extensions are shuffled like Chrome does since v110.
    std::vector<Bytes> extensions;
    {
        HelloBuilder e;
        e.lit("\x00\x00");
        e.begin();
        e.begin();
        e.lit("\x00");
        e.begin();
        e.str(secret.domain.data(), secret.domain.size());
        e.end();
        e.end();
        e.end();
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x05\x00\x05\x01\x00\x00\x00\x00");
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x0a\x00\x0a\x00\x08");
        e.grease(grease[4]);
        e.lit("\x00\x1d\x00\x17\x00\x18");
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x0b\x00\x02\x01\x00");
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x0d\x00\x12\x00\x10\x04\x03\x08\x04\x04\x01\x05\x03\x08\x05"
              "\x05\x01\x08\x06\x06\x01");
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x10\x00\x0e\x00\x0c\x02\x68\x32\x08\x68\x74\x74\x70\x2f\x31\x2e\x31");
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x12\x00\x00");
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x17\x00\x00");
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x1b\x00\x03\x02\x00\x02");
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x23\x00\x00");
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x2b\x00\x07\x06");
        e.grease(grease[6]);
        e.lit("\x03\x04\x03\x03");
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x2d\x00\x02\x01\x01");
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\x00\x33\x00\x2b\x00\x29");
        e.grease(grease[4]);
        e.lit("\x00\x01\x00\x00\x1d\x00\x20");
        e.bytes(key, 32);
        extensions.push_back(e.take());
    }
    {
        HelloBuilder e;
        e.lit("\xff\x01\x00\x01\x00");
        extensions.push_back(e.take());
    }
    for (std::size_t i = extensions.size(); i > 1; --i) {
        std::uint32_t r = 0;
        (void)secure_random(reinterpret_cast<std::uint8_t*>(&r), sizeof(r));
        std::swap(extensions[i - 1], extensions[r % i]);
    }

    HelloBuilder h;
    h.lit("\x16\x03\x01");
    h.begin();
    h.lit("\x01\x00");
    h.begin();
    h.lit("\x03\x03");
    h.zero(32);
    h.lit("\x20");
    h.random(32);
    h.lit("\x00\x20");
    h.grease(grease[0]);
    h.lit("\x13\x01\x13\x02\x13\x03\xc0\x2b\xc0\x2f\xc0\x2c\xc0\x30\xcc\xa9\xcc\xa8"
          "\xc0\x13\xc0\x14\x00\x9c\x00\x9d\x00\x2f\x00\x35\x01\x00");
    h.begin();
    h.grease(grease[2]);
    h.lit("\x00\x00");
    for (const Bytes& extension : extensions) h.bytes(extension.data(), extension.size());
    h.grease(grease[3]);
    h.lit("\x00\x01\x00");
    const int padding = 513 - static_cast<int>(h.size());
    if (padding > 0) {
        h.lit("\x00\x15");
        h.begin();
        h.zero(static_cast<std::size_t>(padding));
        h.end();
    }
    h.end();
    h.end();
    h.end();
    Bytes hello = h.take();

    std::uint8_t digest[32];
    (void)hmac_sha256(secret.key, 16, hello.data(), hello.size(), digest);
    const std::int64_t now_seconds = unix_time_microseconds() / 1000000LL;
    const std::uint32_t stamp = read_le32(digest + 28) ^ static_cast<std::uint32_t>(now_seconds);
    write_le32(digest + 28, stamp);
    std::memcpy(hello.data() + 11, digest, 32);
    return hello;
}

// Padded intermediate appends 0-15 random bytes and the count may itself be a
// multiple of 4, so rounding down to a word is not enough: an abridged frame
// handed upward must carry exactly the MTProto packet. The packet's own shape
// says where it ends:
//   transport error   4 bytes (negative int32), padded
//   plain message     auth_key_id 0 (8) + msg_id (8) + length (4) + body
//   encrypted message auth_key_id (8) + msg_key (16) + 16-byte AES blocks
std::size_t unpadded_length(const std::uint8_t* frame, std::size_t length) {
    const std::size_t words = length & ~static_cast<std::size_t>(3);
    if (length < 8) return std::min<std::size_t>(words, 4);
    bool plain = true;
    for (int i = 0; i < 8; ++i) plain = plain && frame[i] == 0;
    if (plain) {
        if (length < 20) return words;
        const std::size_t body = read_le32(frame + 16);
        if (body <= length - 20) return 20 + body;
        return words;
    }
    // The smallest encrypted message is 24 + 32 bytes (salt, session id,
    // msg_id, seqno, length); anything shorter is a padded error code.
    if (length < 24 + 32) return 4;
    return 24 + ((length - 24) / 16) * 16;
}

constexpr std::size_t kMaxTlsRecord = 16384;
constexpr std::size_t kMaxIncomingTlsRecord = 16384 + 2048;
constexpr std::size_t kOutboundHighWater = 512 * 1024;
constexpr std::size_t kMaxHandshakeBuffer = 64 * 1024;

std::string base64_basic(const std::string& user, const std::string& pass) {
    return base64_encode(user + ":" + pass);
}

}  // namespace

// ─────────────────────────────── transport ────────────────────────────────

struct ProxyTransport::Impl {
    enum class Stage {
        // SOCKS5
        SocksGreeting,
        SocksAuth,
        SocksConnect,
        // HTTP
        HttpResponse,
        // MTProto fake TLS
        TlsServerHello,
        Ready,
    };

    ProxyType type = ProxyType::None;
    ProxyConfig config;
    MtProtoSecret secret;
    std::uint8_t dc_ip[4]{};
    std::uint16_t dc_port = 0;
    std::int32_t dc_id = 0;

    Stage stage = Stage::Ready;
    bool started = false;

    Bytes out_wire;          // bytes waiting for the socket
    std::size_t out_offset = 0;
    Bytes in_raw;            // bytes read from the socket, not yet consumed

    // MTProto proxy state
    AesCtr encryptor;
    AesCtr decryptor;
    Bytes pending_header;    // obfuscated2 init, sent with the first data
    bool padded = false;     // 0xdddddddd framing
    bool tls = false;
    bool first_tls_record = true;
    bool swallowed_preamble = false;
    Bytes upper_out;         // abridged stream from upper layer not yet framed
    Bytes obf_in;            // decrypted proxy stream not yet re-framed
    std::uint8_t client_random[32]{};

    bool connected_ipv4(const std::string& address) {
        in_addr parsed{};
        if (inet_pton(AF_INET, address.c_str(), &parsed) != 1) return false;
        std::memcpy(dc_ip, &parsed.s_addr, 4);
        return true;
    }

    std::string dc_endpoint() const {
        char text[32];
        std::snprintf(text, sizeof(text), "%u.%u.%u.%u:%u", dc_ip[0], dc_ip[1], dc_ip[2],
                      dc_ip[3], static_cast<unsigned>(dc_port));
        return text;
    }

    // ── socket helpers ──

    IoStatus flush(int fd, std::string& error) {
        while (out_offset < out_wire.size()) {
            int flags = 0;
#ifdef MSG_NOSIGNAL
            flags |= MSG_NOSIGNAL;
#endif
            const ssize_t result = ::send(fd, out_wire.data() + out_offset,
                                          out_wire.size() - out_offset, flags);
            if (result > 0) {
                out_offset += static_cast<std::size_t>(result);
                continue;
            }
            if (result == 0) return IoStatus::Closed;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return IoStatus::WouldBlock;
            if (errno == EINTR) continue;
            error = std::string("proxy send: ") + std::strerror(errno);
            return IoStatus::Error;
        }
        out_wire.clear();
        out_offset = 0;
        return IoStatus::Complete;
    }

    // Reads whatever is available into in_raw.
    IoStatus fill(int fd, std::string& error) {
        std::uint8_t buffer[8192];
        const ssize_t result = ::recv(fd, buffer, sizeof(buffer), 0);
        if (result > 0) {
            in_raw.insert(in_raw.end(), buffer, buffer + result);
            return IoStatus::Complete;
        }
        if (result == 0) return IoStatus::Closed;
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return IoStatus::WouldBlock;
        }
        error = std::string("proxy recv: ") + std::strerror(errno);
        return IoStatus::Error;
    }

    void consume(std::size_t size) {
        in_raw.erase(in_raw.begin(), in_raw.begin() + static_cast<std::ptrdiff_t>(size));
    }

    // ── handshake ──

    bool start(std::string& error) {
        started = true;
        switch (type) {
            case ProxyType::Socks5: {
                const bool auth = !config.username.empty() || !config.password.empty();
                if (auth) out_wire = {0x05, 0x02, 0x00, 0x02};
                else out_wire = {0x05, 0x01, 0x00};
                stage = Stage::SocksGreeting;
                return true;
            }
            case ProxyType::Http: {
                const std::string endpoint = dc_endpoint();
                std::string request = "CONNECT " + endpoint + " HTTP/1.1\r\nHost: " + endpoint +
                                      "\r\nUser-Agent: Sporegram\r\nProxy-Connection: Keep-Alive\r\n";
                if (!config.username.empty() || !config.password.empty()) {
                    request += "Proxy-Authorization: Basic " +
                               base64_basic(config.username, config.password) + "\r\n";
                }
                request += "\r\n";
                out_wire.assign(request.begin(), request.end());
                stage = Stage::HttpResponse;
                return true;
            }
            case ProxyType::MtProto: {
                if (!init_obfuscation(error)) return false;
                if (tls) {
                    out_wire = build_client_hello(secret);
                    if (out_wire.size() < 43) {
                        error = "could not build TLS hello";
                        return false;
                    }
                    std::memcpy(client_random, out_wire.data() + 11, 32);
                    stage = Stage::TlsServerHello;
                } else {
                    stage = Stage::Ready;
                }
                return true;
            }
            case ProxyType::None:
                break;
        }
        error = "proxy type is not set";
        return false;
    }

    bool init_obfuscation(std::string& error) {
        padded = secret.kind != MtProtoSecret::Kind::Plain;
        tls = secret.kind == MtProtoSecret::Kind::FakeTls;
        std::uint8_t header[64];
        for (int attempt = 0;; ++attempt) {
            if (attempt > 64 || !secure_random(header, sizeof(header))) {
                error = "secure random failed for MTProto proxy";
                return false;
            }
            if (header[0] == 0xef) continue;
            const std::uint32_t first = read_le32(header);
            if (first == 0x44414548 || first == 0x54534f50 || first == 0x20544547 ||
                first == 0x4954504f || first == 0xeeeeeeee || first == 0xdddddddd ||
                first == 0x02010316) {
                continue;
            }
            if (read_le32(header + 4) == 0) continue;
            break;
        }
        write_le32(header + 56, padded ? 0xddddddddU : 0xefefefefU);
        const std::int16_t dc = static_cast<std::int16_t>(dc_id);
        header[60] = static_cast<std::uint8_t>(static_cast<std::uint16_t>(dc));
        header[61] = static_cast<std::uint8_t>(static_cast<std::uint16_t>(dc) >> 8);

        std::uint8_t reversed[64];
        for (int i = 0; i < 64; ++i) reversed[i] = header[63 - i];

        auto derive = [&](const std::uint8_t* source, std::uint8_t key[32]) {
            std::uint8_t material[48];
            std::memcpy(material, source + 8, 32);
            std::memcpy(material + 32, secret.key, 16);
            return sha256(material, sizeof(material), key);
        };
        std::uint8_t encrypt_key[32];
        std::uint8_t decrypt_key[32];
        if (!derive(header, encrypt_key) || !derive(reversed, decrypt_key) ||
            !encryptor.init(encrypt_key, header + 40) ||
            !decryptor.init(decrypt_key, reversed + 40)) {
            error = "MTProto proxy cipher setup failed";
            return false;
        }
        std::uint8_t encrypted[64];
        std::memcpy(encrypted, header, 64);
        if (!encryptor.apply(encrypted, 64)) {
            error = "MTProto proxy cipher failed";
            return false;
        }
        std::memcpy(header + 56, encrypted + 56, 8);
        pending_header.assign(header, header + 64);
        return true;
    }

    // Returns Complete when this stage advanced, WouldBlock when it needs
    // more input, Error on a protocol failure.
    IoStatus step(std::string& error) {
        switch (stage) {
            case Stage::SocksGreeting: {
                if (in_raw.size() < 2) return IoStatus::WouldBlock;
                if (in_raw[0] != 0x05) {
                    error = "SOCKS5 proxy sent an invalid reply";
                    return IoStatus::Error;
                }
                const std::uint8_t method = in_raw[1];
                consume(2);
                if (method == 0x00) {
                    queue_socks_connect();
                    return IoStatus::Complete;
                }
                if (method == 0x02 && (!config.username.empty() || !config.password.empty())) {
                    out_wire.push_back(0x01);
                    out_wire.push_back(static_cast<std::uint8_t>(config.username.size()));
                    out_wire.insert(out_wire.end(), config.username.begin(), config.username.end());
                    out_wire.push_back(static_cast<std::uint8_t>(config.password.size()));
                    out_wire.insert(out_wire.end(), config.password.begin(), config.password.end());
                    stage = Stage::SocksAuth;
                    return IoStatus::Complete;
                }
                error = method == 0x02 ? "SOCKS5 proxy requires a username and password"
                                       : "SOCKS5 proxy rejected the authentication methods";
                return IoStatus::Error;
            }
            case Stage::SocksAuth: {
                if (in_raw.size() < 2) return IoStatus::WouldBlock;
                const std::uint8_t status = in_raw[1];
                consume(2);
                if (status != 0x00) {
                    error = "SOCKS5 proxy rejected the username or password";
                    return IoStatus::Error;
                }
                queue_socks_connect();
                return IoStatus::Complete;
            }
            case Stage::SocksConnect: {
                if (in_raw.size() < 5) return IoStatus::WouldBlock;
                if (in_raw[0] != 0x05) {
                    error = "SOCKS5 proxy sent an invalid connect reply";
                    return IoStatus::Error;
                }
                if (in_raw[1] != 0x00) {
                    static const char* const kReasons[] = {
                        "succeeded", "general failure", "connection not allowed by ruleset",
                        "network unreachable", "host unreachable", "connection refused",
                        "TTL expired", "command not supported", "address type not supported"};
                    const std::uint8_t code = in_raw[1];
                    error = std::string("SOCKS5 proxy: ") +
                            (code < 9 ? kReasons[code] : "unknown error ") +
                            (code < 9 ? "" : std::to_string(code));
                    return IoStatus::Error;
                }
                std::size_t need = 0;
                switch (in_raw[3]) {
                    case 0x01: need = 4 + 4 + 2; break;
                    case 0x04: need = 4 + 16 + 2; break;
                    case 0x03: need = 4 + 1 + static_cast<std::size_t>(in_raw[4]) + 2; break;
                    default:
                        error = "SOCKS5 proxy sent an unknown address type";
                        return IoStatus::Error;
                }
                if (in_raw.size() < need) return IoStatus::WouldBlock;
                consume(need);
                stage = Stage::Ready;
                return IoStatus::Complete;
            }
            case Stage::HttpResponse: {
                static const char kEnd[] = "\r\n\r\n";
                const auto end = std::search(in_raw.begin(), in_raw.end(), kEnd, kEnd + 4);
                if (end == in_raw.end()) {
                    if (in_raw.size() > 16384) {
                        error = "HTTP proxy response is too long";
                        return IoStatus::Error;
                    }
                    return IoStatus::WouldBlock;
                }
                const std::string head(in_raw.begin(), end);
                const std::size_t line_end = head.find("\r\n");
                const std::string status_line = head.substr(0, line_end);
                int code = 0;
                const std::size_t space = status_line.find(' ');
                if (status_line.compare(0, 5, "HTTP/") == 0 && space != std::string::npos) {
                    code = std::atoi(status_line.c_str() + space + 1);
                }
                if (code < 200 || code > 299) {
                    error = code == 407 ? "HTTP proxy requires authentication"
                                        : "HTTP proxy refused CONNECT: " +
                                              (status_line.empty() ? std::string("no status")
                                                                   : status_line.substr(0, 80));
                    return IoStatus::Error;
                }
                consume(static_cast<std::size_t>(end - in_raw.begin()) + 4);
                stage = Stage::Ready;
                return IoStatus::Complete;
            }
            case Stage::TlsServerHello: {
                // 16 03 03 len ServerHello, then 14 03 03 00 01 01 17 03 03 len data.
                static const std::uint8_t kFirst[] = {0x16, 0x03, 0x03};
                static const std::uint8_t kSecond[] = {0x14, 0x03, 0x03, 0x00, 0x01, 0x01,
                                                       0x17, 0x03, 0x03};
                std::size_t at = 0;
                for (int part = 0; part < 2; ++part) {
                    const std::uint8_t* prefix = part == 0 ? kFirst : kSecond;
                    const std::size_t prefix_size = part == 0 ? sizeof(kFirst) : sizeof(kSecond);
                    const std::size_t available = in_raw.size() - at;
                    const std::size_t compare = std::min(available, prefix_size);
                    if (std::memcmp(in_raw.data() + at, prefix, compare) != 0) {
                        error = "MTProto proxy TLS response is invalid (wrong secret or not a fake-TLS proxy)";
                        return IoStatus::Error;
                    }
                    if (available < prefix_size + 2) return IoStatus::WouldBlock;
                    const std::size_t length = (static_cast<std::size_t>(in_raw[at + prefix_size]) << 8) |
                                               in_raw[at + prefix_size + 1];
                    at += prefix_size + 2;
                    if (in_raw.size() - at < length) {
                        if (in_raw.size() > kMaxHandshakeBuffer) {
                            error = "MTProto proxy TLS response is too long";
                            return IoStatus::Error;
                        }
                        return IoStatus::WouldBlock;
                    }
                    at += length;
                }
                if (at < 43) {
                    error = "MTProto proxy TLS response is too short";
                    return IoStatus::Error;
                }
                Bytes response(in_raw.begin(), in_raw.begin() + static_cast<std::ptrdiff_t>(at));
                std::uint8_t server_random[32];
                std::memcpy(server_random, response.data() + 11, 32);
                std::memset(response.data() + 11, 0, 32);
                Bytes signed_data(client_random, client_random + 32);
                signed_data.insert(signed_data.end(), response.begin(), response.end());
                std::uint8_t expected[32];
                if (!hmac_sha256(secret.key, 16, signed_data.data(), signed_data.size(), expected) ||
                    std::memcmp(expected, server_random, 32) != 0) {
                    error = "MTProto proxy TLS response hash mismatch (wrong secret?)";
                    return IoStatus::Error;
                }
                consume(at);
                stage = Stage::Ready;
                return IoStatus::Complete;
            }
            case Stage::Ready:
                return IoStatus::Complete;
        }
        return IoStatus::Error;
    }

    void queue_socks_connect() {
        out_wire.push_back(0x05);
        out_wire.push_back(0x01);
        out_wire.push_back(0x00);
        out_wire.push_back(0x01);
        out_wire.insert(out_wire.end(), dc_ip, dc_ip + 4);
        out_wire.push_back(static_cast<std::uint8_t>(dc_port >> 8));
        out_wire.push_back(static_cast<std::uint8_t>(dc_port));
        stage = Stage::SocksConnect;
    }

    IoStatus handshake(int fd, std::string& error) {
        if (!started && !start(error)) return IoStatus::Error;
        for (int guard = 0; guard < 64; ++guard) {
            const IoStatus flushed = flush(fd, error);
            if (flushed == IoStatus::Error) return flushed;
            if (flushed == IoStatus::Closed) {
                error = "proxy closed the connection during handshake";
                return IoStatus::Error;
            }
            if (stage == Stage::Ready) {
                return flushed == IoStatus::Complete ? IoStatus::Complete : IoStatus::WouldBlock;
            }
            const IoStatus advanced = step(error);
            if (advanced == IoStatus::Error) return advanced;
            if (advanced == IoStatus::Complete) continue;
            // Needs more input.
            const IoStatus filled = fill(fd, error);
            if (filled == IoStatus::Complete) continue;
            if (filled == IoStatus::WouldBlock) return IoStatus::WouldBlock;
            if (filled == IoStatus::Closed) {
                error = type == ProxyType::MtProto
                            ? "MTProto proxy closed the connection (wrong secret?)"
                            : "proxy closed the connection during handshake";
            }
            return IoStatus::Error;
        }
        return IoStatus::WouldBlock;
    }

    // ── outbound conversion ──

    void emit_obfuscated(Bytes data) {
        // `data` is already encrypted.
        if (!pending_header.empty()) {
            data.insert(data.begin(), pending_header.begin(), pending_header.end());
            pending_header.clear();
        }
        if (!tls) {
            out_wire.insert(out_wire.end(), data.begin(), data.end());
            return;
        }
        std::size_t at = 0;
        while (at < data.size()) {
            if (first_tls_record) {
                static const std::uint8_t kCcs[] = {0x14, 0x03, 0x03, 0x00, 0x01, 0x01};
                out_wire.insert(out_wire.end(), kCcs, kCcs + sizeof(kCcs));
                first_tls_record = false;
            }
            const std::size_t chunk = std::min(kMaxTlsRecord, data.size() - at);
            out_wire.push_back(0x17);
            out_wire.push_back(0x03);
            out_wire.push_back(0x03);
            out_wire.push_back(static_cast<std::uint8_t>(chunk >> 8));
            out_wire.push_back(static_cast<std::uint8_t>(chunk));
            out_wire.insert(out_wire.end(), data.begin() + static_cast<std::ptrdiff_t>(at),
                            data.begin() + static_cast<std::ptrdiff_t>(at + chunk));
            at += chunk;
        }
    }

    bool accept_upper(const std::uint8_t* data, std::size_t size, std::string& error) {
        if (type != ProxyType::MtProto) {
            out_wire.insert(out_wire.end(), data, data + size);
            return true;
        }
        std::size_t at = 0;
        if (!swallowed_preamble && size > 0) {
            // The upper layer always opens with the abridged marker; the
            // proxy header already names the transport, so it never goes out.
            if (data[0] != 0xef) {
                error = "MTProto proxy expects the abridged transport";
                return false;
            }
            swallowed_preamble = true;
            at = 1;
        }
        if (at >= size) return true;
        if (!padded) {
            Bytes chunk(data + at, data + size);
            if (!encryptor.apply(chunk.data(), chunk.size())) {
                error = "MTProto proxy cipher failed";
                return false;
            }
            emit_obfuscated(std::move(chunk));
            return true;
        }
        upper_out.insert(upper_out.end(), data + at, data + size);
        // Abridged → padded intermediate, one complete frame at a time.
        std::size_t offset = 0;
        while (offset < upper_out.size()) {
            const std::uint8_t first = upper_out[offset];
            std::size_t header = 1;
            std::size_t words = first & 0x7f;
            const bool quick_ack = (first & 0x80) != 0;
            if (words == 0x7f) {
                if (upper_out.size() - offset < 4) break;
                words = static_cast<std::size_t>(upper_out[offset + 1]) |
                        (static_cast<std::size_t>(upper_out[offset + 2]) << 8) |
                        (static_cast<std::size_t>(upper_out[offset + 3]) << 16);
                header = 4;
            }
            const std::size_t length = words * 4;
            if (upper_out.size() - offset < header + length) break;
            std::uint8_t pad_random = 0;
            (void)secure_random(&pad_random, 1);
            const std::size_t pad = pad_random % 16;
            Bytes frame(4 + length + pad);
            std::uint32_t declared = static_cast<std::uint32_t>(length + pad);
            if (quick_ack) declared |= 0x80000000U;
            write_le32(frame.data(), declared);
            std::memcpy(frame.data() + 4, upper_out.data() + offset + header, length);
            if (pad != 0) (void)secure_random(frame.data() + 4 + length, pad);
            if (!encryptor.apply(frame.data(), frame.size())) {
                error = "MTProto proxy cipher failed";
                return false;
            }
            emit_obfuscated(std::move(frame));
            offset += header + length;
        }
        upper_out.erase(upper_out.begin(), upper_out.begin() + static_cast<std::ptrdiff_t>(offset));
        return true;
    }

    // ── inbound conversion ──

    bool deliver(std::vector<std::uint8_t>& destination, std::string& error) {
        if (type != ProxyType::MtProto) {
            destination.insert(destination.end(), in_raw.begin(), in_raw.end());
            in_raw.clear();
            return true;
        }
        Bytes plain;
        if (tls) {
            std::size_t at = 0;
            while (in_raw.size() - at >= 5) {
                const std::uint8_t record = in_raw[at];
                if ((record != 0x17 && record != 0x14) || in_raw[at + 1] != 0x03 ||
                    in_raw[at + 2] != 0x03) {
                    error = "MTProto proxy sent an invalid TLS record";
                    return false;
                }
                const std::size_t length = (static_cast<std::size_t>(in_raw[at + 3]) << 8) |
                                           in_raw[at + 4];
                if (length > kMaxIncomingTlsRecord) {
                    error = "MTProto proxy sent an oversized TLS record";
                    return false;
                }
                if (in_raw.size() - at < 5 + length) break;
                if (record == 0x17) {
                    plain.insert(plain.end(), in_raw.begin() + static_cast<std::ptrdiff_t>(at + 5),
                                 in_raw.begin() + static_cast<std::ptrdiff_t>(at + 5 + length));
                }
                at += 5 + length;
            }
            consume(at);
        } else {
            plain.swap(in_raw);
            in_raw.clear();
        }
        if (!decryptor.apply(plain.data(), plain.size())) {
            error = "MTProto proxy cipher failed";
            return false;
        }
        if (!padded) {
            destination.insert(destination.end(), plain.begin(), plain.end());
            return true;
        }
        obf_in.insert(obf_in.end(), plain.begin(), plain.end());
        std::size_t offset = 0;
        while (obf_in.size() - offset >= 4) {
            const std::uint32_t declared = read_le32(obf_in.data() + offset);
            if ((declared & 0x80000000U) != 0) {
                // A bare quick-ack token: the abridged decoder above has no
                // use for it, so it is dropped here.
                offset += 4;
                continue;
            }
            const std::size_t length = declared;
            if (length > 16 * 1024 * 1024) {
                error = "MTProto proxy sent an oversized frame";
                return false;
            }
            if (obf_in.size() - offset - 4 < length) break;
            const std::size_t payload =
                unpadded_length(obf_in.data() + offset + 4, length);
            const std::size_t words = payload / 4;
            if (words > 0) {
                if (words < 0x7f) {
                    destination.push_back(static_cast<std::uint8_t>(words));
                } else {
                    destination.push_back(0x7f);
                    destination.push_back(static_cast<std::uint8_t>(words));
                    destination.push_back(static_cast<std::uint8_t>(words >> 8));
                    destination.push_back(static_cast<std::uint8_t>(words >> 16));
                }
                destination.insert(destination.end(),
                                   obf_in.begin() + static_cast<std::ptrdiff_t>(offset + 4),
                                   obf_in.begin() + static_cast<std::ptrdiff_t>(offset + 4 + payload));
            }
            offset += 4 + length;
        }
        obf_in.erase(obf_in.begin(), obf_in.begin() + static_cast<std::ptrdiff_t>(offset));
        return true;
    }
};

ProxyTransport::ProxyTransport(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
ProxyTransport::~ProxyTransport() = default;

std::unique_ptr<ProxyTransport> ProxyTransport::create(const ProxyConfig& config,
                                                       const std::string& dc_address,
                                                       std::uint16_t dc_port, std::int32_t dc_id,
                                                       std::string& error) {
    auto impl = std::make_unique<Impl>();
    impl->type = config.type;
    impl->config = config;
    impl->dc_port = dc_port;
    impl->dc_id = dc_id;
    if (!impl->connected_ipv4(dc_address)) {
        error = "session has an invalid DC address";
        return nullptr;
    }
    if (config.type == ProxyType::MtProto) {
        if (!decode_mtproto_secret(config.secret, impl->secret, error)) return nullptr;
        if (dc_id == 0) {
            error = "MTProto proxy needs a DC id";
            return nullptr;
        }
    } else if (config.type == ProxyType::Socks5) {
        if (config.username.size() > 255 || config.password.size() > 255) {
            error = "SOCKS5 credentials are too long";
            return nullptr;
        }
    } else if (config.type != ProxyType::Http) {
        error = "proxy type is not set";
        return nullptr;
    }
    return std::unique_ptr<ProxyTransport>(new ProxyTransport(std::move(impl)));
}

IoStatus ProxyTransport::handshake(int fd, std::string& error) {
    return impl_->handshake(fd, error);
}

IoStatus ProxyTransport::send(int fd, const std::uint8_t* data, std::size_t size,
                              std::size_t& sent, std::string& error) {
    sent = 0;
    // Push out what is already queued first; only refuse new bytes when the
    // socket is genuinely backed up.
    IoStatus flushed = impl_->flush(fd, error);
    if (flushed == IoStatus::Error || flushed == IoStatus::Closed) return flushed;
    if (size == 0) return IoStatus::Complete;
    if (impl_->out_wire.size() - impl_->out_offset >= kOutboundHighWater) {
        return IoStatus::WouldBlock;
    }
    if (!impl_->accept_upper(data, size, error)) return IoStatus::Error;
    sent = size;
    flushed = impl_->flush(fd, error);
    if (flushed == IoStatus::Error || flushed == IoStatus::Closed) return flushed;
    return IoStatus::Complete;
}

IoStatus ProxyTransport::receive(int fd, std::vector<std::uint8_t>& destination,
                                 std::string& error) {
    // Anything left over from a WouldBlock in send() must not wait for the
    // next send: the reply it is waiting for would never come.
    const IoStatus flushed = impl_->flush(fd, error);
    if (flushed == IoStatus::Error || flushed == IoStatus::Closed) return flushed;
    const std::size_t before = destination.size();
    // Bytes that arrived with the end of the handshake.
    if (!impl_->in_raw.empty() && !impl_->deliver(destination, error)) return IoStatus::Error;
    for (int reads = 0; reads < 8 && destination.size() == before; ++reads) {
        const IoStatus filled = impl_->fill(fd, error);
        if (filled == IoStatus::WouldBlock) break;
        if (filled != IoStatus::Complete) return filled;
        if (!impl_->deliver(destination, error)) return IoStatus::Error;
    }
    return destination.size() == before ? IoStatus::WouldBlock : IoStatus::Complete;
}

}  // namespace tg3ds::platform
