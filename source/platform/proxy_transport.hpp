#pragma once

// Internal to source/platform: the byte-level proxy layer TcpSocket owns while
// a proxy is configured. Nothing above platform:: should include this.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "tg3ds/platform/network.hpp"
#include "tg3ds/platform/proxy.hpp"

namespace tg3ds::platform {

// Decoded MTProto proxy secret.
struct MtProtoSecret {
    enum class Kind { Plain, Padded, FakeTls };
    Kind kind = Kind::Plain;
    std::uint8_t key[16]{};
    std::string domain;  // FakeTls only
};

// Accepts hex, base64url and base64 encodings as found in tg:// links.
bool decode_mtproto_secret(const std::string& text, MtProtoSecret& out,
                           std::string& error);

// IPv4 resolution for proxy host names. Literals are parsed directly; names
// go through getaddrinfo once and are cached so reconnect storms do not turn
// into repeated blocking lookups. On a failed refresh a stale entry is used.
// `address` is in network byte order.
bool resolve_proxy_ipv4(const std::string& host, std::uint32_t& address,
                        std::string& error);

class ProxyTransport {
public:
    static std::unique_ptr<ProxyTransport> create(
        const ProxyConfig& config, const std::string& dc_address,
        std::uint16_t dc_port, std::int32_t dc_id, std::string& error);

    ~ProxyTransport();
    ProxyTransport(const ProxyTransport&) = delete;
    ProxyTransport& operator=(const ProxyTransport&) = delete;

    // Drives the proxy handshake on an already connected non-blocking fd.
    // Complete once application data may flow.
    IoStatus handshake(int fd, std::string& error);
    // Same contract as TcpSocket::send_some. Bytes are accepted into an
    // internal (encrypted / re-framed) buffer; that buffer is flushed here and
    // on every receive().
    IoStatus send(int fd, const std::uint8_t* data, std::size_t size,
                  std::size_t& sent, std::string& error);
    // Same contract as TcpSocket::receive_some: appends upper-layer bytes
    // (plain abridged stream) to destination.
    IoStatus receive(int fd, std::vector<std::uint8_t>& destination,
                     std::string& error);

    struct Impl;

private:
    explicit ProxyTransport(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace tg3ds::platform
