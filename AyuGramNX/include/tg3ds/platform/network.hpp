#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace tg3ds::platform {

class NetworkRuntime {
public:
    NetworkRuntime() = default;
    NetworkRuntime(const NetworkRuntime&) = delete;
    NetworkRuntime& operator=(const NetworkRuntime&) = delete;
    ~NetworkRuntime();

    bool initialize(std::string& error);
    bool ready() const;
    bool link_ready() const; // Read-only, never starts a Wi-Fi connection.
    // Raw AC association status, or -1 when the service is unavailable. Only
    // for diagnostics; use link_ready() to decide anything.
    int link_status() const;
    // Hold ndm's infrastructure lock so a closing shell cannot hand the radio
    // to StreetPass. Only while the user has asked to stay connected with the
    // lid shut: held permanently it would also block StreetPass through an
    // ordinary sleep, which is the console's normal behaviour and not ours to
    // take away. Idempotent; every step is optional and failure is silent.
    void set_network_exclusive(bool hold);
    // True when that lock is actually held.
    bool exclusive_network() const;
    // A small public HTTP request proves that the 3DS socket stack can resolve
    // a host and complete an ordinary internet request. It is deliberately
    // separate from the Telegram endpoint probe so a reachable internet does
    // not get confused with a reachable Telegram DC.
    bool probe_internet(std::int64_t timeout_ms, std::string& detail);
    // The first MTProto handshake carries a wall-clock message id. On 3DS
    // the RTC can be stale even when the system is online, so refresh a
    // process-local clock offset before a first-run auth exchange.
    bool synchronize_clock(std::int64_t timeout_ms, std::string& error);

private:
#ifdef __3DS__
    void* soc_buffer_ = nullptr;
    bool soc_ready_ = false;
    bool ps_ready_ = false;
    bool ac_ready_ = false;
    bool ndm_ready_ = false;
    bool ndm_exclusive_ = false;
#else
    bool ready_ = false;
#endif
};

#if defined(TG3DS_TESTING)
void set_network_link_test_ready(int ready); // -1 restores platform status.
#endif

enum class IoStatus {
    Complete,
    WouldBlock,
    Closed,
    Error,
};

class ProxyTransport;

class TcpSocket {
public:
    struct ConnectState;

    TcpSocket();  // out of line: ProxyTransport is incomplete here
    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;
    ~TcpSocket();

    // When a proxy is configured (platform/proxy.hpp, read at this call) the
    // socket connects to the proxy instead and poll_connect drives its
    // handshake; send_some/receive_some keep carrying the plain 0xef +
    // abridged stream either way. dc_id is required only by MTProto proxies.
    IoStatus begin_connect_ipv4(const std::string& address, std::uint16_t port,
                                std::string& error, std::int32_t dc_id = 0);
    // Direct blocking connector retained for isolated native tools. The app's
    // auth and live transports use begin_connect_ipv4 so Home/sleep/exit can
    // cancel an in-progress connection.
    IoStatus connect_blocking_ipv4(const std::string& address,
                                   std::uint16_t port, std::string& error);
    IoStatus poll_connect(std::string& error);
    IoStatus send_some(const std::uint8_t* data, std::size_t size,
                       std::size_t& sent, std::string& error);
    IoStatus receive_some(std::vector<std::uint8_t>& destination,
                          std::string& error);

    bool connected() const;
    bool open() const;
    void close();

private:
    int fd_ = -1;
    bool connecting_ = false;
    bool connected_ = false;
    // On 3DS, connect() in non-blocking mode is unreliable even though an
    // ordinary blocking socket can reach the same endpoint. The joinable,
    // cancellable worker owns only a shared state object; TcpSocket closes its
    // in-progress descriptor and joins it before the socket runtime exits.
    std::shared_ptr<ConnectState> connect_state_;
    // Present while connecting through / talking to a proxy.
    std::unique_ptr<ProxyTransport> proxy_;
    bool proxy_handshaking_ = false;
    bool tcp_established_ = false;
    IoStatus drive_proxy_handshake(std::string& error);
#ifdef __3DS__
    std::thread connect_thread_;
#endif
};

bool secure_random(std::uint8_t* output, std::size_t size);
std::int64_t unix_time_microseconds();
// Process-local monotonic time for transport deadlines. Unlike Telegram's
// wall clock this value is never adjusted after an HTTP clock sync.
std::int64_t monotonic_time_microseconds();

}  // namespace tg3ds::platform
