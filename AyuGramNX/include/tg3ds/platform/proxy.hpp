#pragma once

#include <cstdint>
#include <string>

// Process-wide proxy selection for Telegram transports.
//
// The proxy is applied inside platform::TcpSocket, so MTProto code above it
// keeps speaking 0xef + abridged frames regardless of the route. set_proxy only
// affects sockets that begin connecting afterwards; an existing connection
// keeps the route it was opened with until it is closed and reconnected.
namespace tg3ds::platform {

enum class ProxyType { None, Socks5, Http, MtProto };

struct ProxyConfig {
    ProxyType type = ProxyType::None;
    std::string host;          // hostname or IPv4
    std::uint16_t port = 0;
    std::string username;      // socks5/http
    std::string password;      // socks5/http
    std::string secret;        // mtproto, hex (32 hex = plain, "dd"+32, "ee"+32+hex(domain)) or base64url form as in tg links
    bool enabled() const { return type != ProxyType::None && !host.empty() && port != 0; }
};

void set_proxy(const ProxyConfig& config);   // thread-safe, affects new connections
ProxyConfig current_proxy();
// Accepts tg://proxy?server=&port=&secret=, https://t.me/proxy?...,
// tg://socks?server=&port=&user=&pass=, t.me/socks?..., socks5://user:pass@host:port
// and http://user:pass@host:port. Parameters are URL-decoded.
bool parse_proxy_link(const std::string& link, ProxyConfig& out, std::string& error);
std::string proxy_to_link(const ProxyConfig& config); // inverse, for display
// key=value lines (type/host/port/username/password/secret), '#' comments;
// a bare proxy link line is accepted as well.
bool load_proxy_file(const std::string& path, ProxyConfig& out);
bool save_proxy_file(const std::string& path, const ProxyConfig& config); // atomic write (tmp + rename)
std::string proxy_summary(const ProxyConfig& config); // e.g. "MTProto · host:443"

}  // namespace tg3ds::platform
