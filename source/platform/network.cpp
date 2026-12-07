#include "tg3ds/platform/network.hpp"

#include "proxy_transport.hpp"
#include "tg3ds/platform/proxy.hpp"

#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <thread>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef __3DS__
#include <3ds.h>
#include <curl/curl.h>
#include <malloc.h>
#include <mbedtls/net_sockets.h>
#endif

#ifdef __SWITCH__
// libnx, for randomGet. The BSD socket layer below needs no header of its own —
// Horizon on Switch exposes it through the ordinary POSIX headers already
// included above — but it does require socketInitializeDefault() at startup,
// which belongs to the entry point rather than to this file.
#include <switch.h>
#endif

namespace tg3ds::platform {
namespace {

#ifdef __3DS__
// Match the known-good TriCord runtime on the same hardware. This is the
// socket-service shared memory, not a Wi-Fi connection command. 3DS homebrew
// expects System Settings to have a saved/active network; the socket layer
// should not compete with the system connection manager.
constexpr std::size_t kSocBufferSize = 0x200000;

constexpr std::uint64_t k3dsToUnixEpochMilliseconds = 2208988800000ULL;
std::atomic<std::int64_t> g_clock_offset_microseconds{0};

std::int64_t raw_unix_time_microseconds() {
    const std::uint64_t clock_milliseconds = osGetTime();
    if (clock_milliseconds < k3dsToUnixEpochMilliseconds) {
        return 0;
    }
    return static_cast<std::int64_t>(
        (clock_milliseconds - k3dsToUnixEpochMilliseconds) * 1000ULL);
}

bool curl_is_initialized() {
    static std::once_flag once;
    static bool initialized = false;
    std::call_once(once, [] {
        initialized = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    });
    return initialized;
}

struct HttpDateCapture {
    std::string date;
};

std::string trim_http_value(std::string value) {
    while (!value.empty() &&
           std::isspace(static_cast<unsigned char>(value.back()))) {
        value.pop_back();
    }
    std::size_t first = 0;
    while (first < value.size() &&
           std::isspace(static_cast<unsigned char>(value[first]))) {
        ++first;
    }
    return value.substr(first);
}

std::size_t capture_http_headers(char* data, std::size_t size,
                                 std::size_t item_count, void* userdata) {
    const std::size_t length = size * item_count;
    auto* capture = static_cast<HttpDateCapture*>(userdata);
    if (capture == nullptr || data == nullptr) return length;

    const std::string line(data, length);
    const std::size_t separator = line.find(':');
    if (separator == std::string::npos) return length;

    std::string name = line.substr(0, separator);
    for (char& character : name) {
        character = static_cast<char>(
            std::tolower(static_cast<unsigned char>(character)));
    }
    if (name == "date") {
        capture->date = trim_http_value(line.substr(separator + 1));
    }
    return length;
}

std::size_t discard_http_body(char*, std::size_t size,
                              std::size_t item_count, void*) {
    return size * item_count;
}

std::int64_t days_from_civil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned year_of_era = static_cast<unsigned>(year - era * 400);
    const unsigned month_of_year = month > 2 ? month - 3 : month + 9;
    const unsigned day_of_year =
        (153 * month_of_year + 2) / 5 + day - 1;
    const unsigned day_of_era =
        year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return static_cast<std::int64_t>(era) * 146097 +
           static_cast<std::int64_t>(day_of_era) - 719468;
}

bool parse_http_date(const std::string& value, std::int64_t& seconds) {
    char month_name[4]{};
    int day = 0;
    int year = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    if (std::sscanf(value.c_str(), "%*s %d %3s %d %d:%d:%d GMT", &day,
                    month_name, &year, &hour, &minute, &second) != 6) {
        return false;
    }

    static constexpr const char* kMonths[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    unsigned month = 0;
    for (unsigned index = 0; index < 12; ++index) {
        if (std::strcmp(month_name, kMonths[index]) == 0) {
            month = index + 1;
            break;
        }
    }
    if (month == 0 || day < 1 || day > 31 || year < 1970 || hour < 0 ||
        hour > 23 || minute < 0 || minute > 59 || second < 0 ||
        second > 60) {
        return false;
    }

    seconds = days_from_civil(year, month, static_cast<unsigned>(day)) *
                  86400LL +
              static_cast<std::int64_t>(hour) * 3600LL +
              static_cast<std::int64_t>(minute) * 60LL + second;
    return true;
}

std::string result_error(const char* operation, Result result) {
    char buffer[96]{};
    std::snprintf(buffer, sizeof(buffer), "%s (0x%08lX)", operation,
                  static_cast<unsigned long>(result));
    return buffer;
}
#endif

std::string socket_error(const char* operation) {
    const int code = errno;
    std::string result(operation);
    result += ": errno ";
    result += std::to_string(code);
    const char* description = std::strerror(code);
    if (description != nullptr && *description != '\0') {
        result += " (";
        result += description;
        result += ")";
    }
    return result;
}

#ifdef __3DS__
std::string mbedtls_socket_error(const char* operation, int result) {
    char code[32]{};
    std::snprintf(code, sizeof(code), "0x%08X",
                  static_cast<unsigned int>(-result));
    std::string detail(operation);
    detail += ": mbedTLS ";
    detail += code;
    detail += ", ";
    detail += socket_error("socket");
    return detail;
}
#endif

bool set_nonblocking(int fd, std::string& error) {
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        error = socket_error("fcntl");
        return false;
    }
    return true;
}

bool is_would_block(int value) {
    return value == EAGAIN || value == EWOULDBLOCK;
}

}  // namespace

#ifdef __3DS__
struct TcpSocket::ConnectState {
    std::mutex mutex;
    bool done = false;
    bool cancelled = false;
    int fd = -1;
    int connecting_fd = -1;
    std::string error;
};
#endif

namespace {

#ifdef __3DS__
bool connect_mbedtls_fd(const std::string& address, std::uint16_t port,
                       int& fd, std::string& error) {
    fd = -1;
    error.clear();

    mbedtls_net_context context;
    mbedtls_net_init(&context);
    char port_text[8]{};
    std::snprintf(port_text, sizeof(port_text), "%u",
                  static_cast<unsigned>(port));
    const int result = mbedtls_net_connect(
        &context, address.c_str(), port_text, MBEDTLS_NET_PROTO_TCP);
    if (result != 0) {
        error = mbedtls_socket_error("connect", result);
        mbedtls_net_free(&context);
        return false;
    }

    fd = context.fd;
    context.fd = -1;
    mbedtls_net_free(&context);
    if (fd < 0) {
        error = "connect: mbedTLS returned no socket";
        return false;
    }
    return true;
}

void connect_cancellable_fd(const std::shared_ptr<TcpSocket::ConnectState>& state,
                            const std::string& address, std::uint16_t port) {
    char port_text[8]{};
    std::snprintf(port_text, sizeof(port_text), "%u",
                  static_cast<unsigned>(port));
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* addresses = nullptr;
    const int resolved = getaddrinfo(address.c_str(), port_text, &hints,
                                     &addresses);
    if (resolved != 0 || addresses == nullptr) {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->done = true;
        if (!state->cancelled) state->error = "connect: address unavailable";
        if (addresses != nullptr) freeaddrinfo(addresses);
        return;
    }

    int fd = -1;
    std::string connect_error = "connect: no reachable address";
    for (addrinfo* candidate = addresses; candidate != nullptr;
         candidate = candidate->ai_next) {
        fd = socket(candidate->ai_family, candidate->ai_socktype,
                    candidate->ai_protocol);
        if (fd < 0) {
            connect_error = socket_error("socket");
            continue;
        }
#ifdef SO_SNDTIMEO
        timeval timeout{};
        timeout.tv_sec = 15;
        (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout,
                         sizeof(timeout));
#endif
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->cancelled) {
                state->done = true;
                ::close(fd);
                fd = -1;
                break;
            }
            state->connecting_fd = fd;
        }

        const int connected = connect(
            fd, candidate->ai_addr,
            static_cast<socklen_t>(candidate->ai_addrlen));
        bool worker_owns_fd = false;
        bool cancelled = false;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            cancelled = state->cancelled;
            worker_owns_fd = state->connecting_fd == fd;
            if (worker_owns_fd) state->connecting_fd = -1;
            if (connected == 0 && !cancelled && worker_owns_fd) {
                state->fd = fd;
                fd = -1;
                state->done = true;
            }
        }
        if (connected == 0 && !cancelled) break;
        if (cancelled && !worker_owns_fd) {
            // TcpSocket::close already closed this descriptor to interrupt
            // connect(); never close a possibly reused descriptor twice.
            fd = -1;
        }
        if (fd >= 0) {
            connect_error = socket_error("connect");
            ::close(fd);
            fd = -1;
        }
        if (cancelled) break;
    }
    freeaddrinfo(addresses);

    std::lock_guard<std::mutex> lock(state->mutex);
    state->done = true;
    if (!state->cancelled && state->fd < 0) {
        state->error = std::move(connect_error);
    }
}
#endif

void configure_connected_socket(int fd) {
#if defined(SO_NOSIGPIPE)
    const int enabled = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
#else
    (void)fd;
#endif
}

}  // namespace

NetworkRuntime::~NetworkRuntime() {
#ifdef __3DS__
    set_network_exclusive(false);
    if (ndm_ready_) ndmuExit();
    if (ac_ready_) acExit();
    if (ps_ready_) {
        psExit();
    }
    if (soc_ready_) {
        socExit();
    }
    if (soc_buffer_ != nullptr) {
        free(soc_buffer_);
    }
#elif defined(__SWITCH__)
    if (ready_) {
        socketExit();
    }
#endif
}

bool NetworkRuntime::initialize(std::string& error) {
    error.clear();
#ifdef __3DS__
    if (soc_ready_ && ps_ready_) {
        return true;
    }

    soc_buffer_ = memalign(0x1000, kSocBufferSize);
    if (soc_buffer_ == nullptr) {
        error = "soc buffer allocation failed";
        return false;
    }
    const Result soc_result = socInit(
        reinterpret_cast<u32*>(soc_buffer_), kSocBufferSize);
    if (R_FAILED(soc_result)) {
        error = result_error("soc:U init failed", soc_result);
        free(soc_buffer_);
        soc_buffer_ = nullptr;
        return false;
    }
    soc_ready_ = true;

    const Result ps_result = psInit();
    if (R_FAILED(ps_result)) {
        error = result_error("ps:ps init failed", ps_result);
        socExit();
        soc_ready_ = false;
        free(soc_buffer_);
        soc_buffer_ = nullptr;
        return false;
    }
    ps_ready_ = true;
    ac_ready_ = R_SUCCEEDED(acInit());
#elif defined(__SWITCH__)
    if (ready_) {
        return true;
    }
    // Horizon on Switch speaks BSD sockets through the ordinary POSIX headers,
    // but only after bsd:u is opened. The catch is that it can only be opened
    // once per process, and something else may already have done it — SDL, or
    // this function on an earlier attempt. libnx reports that as a plain
    // failure, indistinguishable from "no socket service at all".
    //
    // So a failed init is not taken at face value: if a socket can still be
    // created, the service is up and whoever opened it does not matter. Failing
    // here instead put the controller into Error three milliseconds after
    // start-up, and left it half-initialised for the next pump to fall over.
    const Result socket_result = socketInitializeDefault();
    if (R_FAILED(socket_result)) {
        const int probe = socket(AF_INET, SOCK_STREAM, 0);
        if (probe < 0) {
            error = "bsd:u socket service unavailable";
            return false;
        }
        close(probe);
    }
    ready_ = true;
#else
    ready_ = true;
#endif
    return true;
}

int NetworkRuntime::link_status() const {
#ifdef __3DS__
    u32 status = 0;
    if (ac_ready_ && R_SUCCEEDED(ACU_GetStatus(&status))) {
        return static_cast<int>(status);
    }
#endif
    return -1;
}

void NetworkRuntime::set_network_exclusive(bool hold) {
#ifdef __3DS__
    if (hold == ndm_exclusive_) return;
    if (!hold) {
        if (!ndm_ready_) return;
        (void)NDMU_UnlockState();
        (void)NDMU_LeaveExclusiveState();
        ndm_exclusive_ = false;
        return;
    }
    // Refusing sleep is not enough on its own, and that is not a guess: on a
    // shell close the system notifies ndm, which hands the radio to
    // StreetPass scheduling and takes the infrastructure link down under a
    // title that is still running - measured here as ENETDOWN two seconds
    // after the lid shut. NDMU_LockState is what suppresses that switch, and
    // it is what Rosalina, ftpd, 3hs and Universal-Updater all take for this
    // exact purpose (devkitPro/libctru#286 was closed pointing at it).
    // The exclusive state alone does NOT do it.
    if (!ndm_ready_) ndm_ready_ = R_SUCCEEDED(ndmuInit());
    if (!ndm_ready_) return;
    if (R_FAILED(NDMU_EnterExclusiveState(NDM_EXCLUSIVE_STATE_INFRASTRUCTURE))) {
        return;
    }
    if (R_FAILED(NDMU_LockState())) {
        // Half-applied is worse than not applied: the daemons would stay
        // suspended for nothing.
        (void)NDMU_LeaveExclusiveState();
        return;
    }
    ndm_exclusive_ = true;
#else
    (void)hold;
#endif
}

bool NetworkRuntime::exclusive_network() const {
#ifdef __3DS__
    return ndm_exclusive_;
#else
    return false;
#endif
}

bool NetworkRuntime::ready() const {
#ifdef __3DS__
    return soc_ready_ && ps_ready_;
#else
    return ready_;
#endif
}

#if defined(TG3DS_TESTING)
namespace { int network_link_test_ready = -1; }
void set_network_link_test_ready(int ready) { network_link_test_ready = ready; }
#endif
bool NetworkRuntime::link_ready() const {
#if defined(TG3DS_TESTING)
    if (network_link_test_ready >= 0) return network_link_test_ready != 0;
#endif
#ifdef __3DS__
    u32 status = 0;
    // AC status3 means associated. If the optional service is unavailable,
    // let the ordinary socket path report errors rather than waiting forever.
    if (ac_ready_ && R_SUCCEEDED(ACU_GetStatus(&status))) return status == 3;
#endif
    return true;
}

bool NetworkRuntime::probe_internet(std::int64_t timeout_ms,
                                    std::string& detail) {
    detail.clear();
    if (!ready()) {
        detail = "network is not initialized";
        return false;
    }
#ifdef __3DS__
    if (!curl_is_initialized()) {
        detail = "http probe is unavailable";
        return false;
    }

    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        detail = "http probe could not start";
        return false;
    }

    if (timeout_ms <= 0) timeout_ms = 3000;
    const long timeout_seconds =
        static_cast<long>((timeout_ms + 999) / 1000);
    curl_easy_setopt(curl, CURLOPT_URL,
                     "http://www.google.com/generate_204");
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, timeout_seconds);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_seconds);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_http_body);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);

    const auto started = std::chrono::steady_clock::now();
    const CURLcode result = curl_easy_perform(curl);
    long response_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);
    curl_easy_cleanup(curl);

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    if (result != CURLE_OK) {
        detail = std::string("google: ") + curl_easy_strerror(result) +
                 " (" + std::to_string(elapsed) + " ms)";
        return false;
    }
    if (response_code <= 0) {
        detail = "google: no HTTP response (" + std::to_string(elapsed) +
                 " ms)";
        return false;
    }
    detail = "google: HTTP " + std::to_string(response_code) + " (" +
             std::to_string(elapsed) + " ms)";
    return true;
#else
    (void)timeout_ms;
    detail = "host network";
    return true;
#endif
}

bool NetworkRuntime::synchronize_clock(std::int64_t timeout_ms,
                                       std::string& error) {
    error.clear();
    if (!ready()) {
        error = "network is not initialized";
        return false;
    }
#ifdef __3DS__
    if (!curl_is_initialized()) {
        error = "clock service is unavailable";
        return false;
    }

    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        error = "clock request could not start";
        return false;
    }

    if (timeout_ms <= 0) timeout_ms = 3000;
    const long timeout_seconds =
        static_cast<long>((timeout_ms + 999) / 1000);
    HttpDateCapture capture;
    curl_easy_setopt(curl, CURLOPT_URL,
                     "http://detectportal.firefox.com/success.txt");
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, timeout_seconds);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_seconds);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_http_body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, capture_http_headers);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &capture);
    const CURLcode result = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    if (result != CURLE_OK) {
        error = curl_easy_strerror(result);
        return false;
    }

    std::int64_t server_seconds = 0;
    if (!parse_http_date(capture.date, server_seconds)) {
        error = "clock response had no usable time";
        return false;
    }
    const std::int64_t local_microseconds = raw_unix_time_microseconds();
    if (local_microseconds == 0) {
        error = "local clock is unavailable";
        return false;
    }
    const std::int64_t server_microseconds = server_seconds * 1000000LL;
    g_clock_offset_microseconds.store(
        server_microseconds - local_microseconds, std::memory_order_relaxed);
    return true;
#else
    (void)timeout_ms;
    return true;
#endif
}

TcpSocket::TcpSocket() = default;

TcpSocket::~TcpSocket() { close(); }

IoStatus TcpSocket::begin_connect_ipv4(const std::string& address,
                                       std::uint16_t port,
                                       std::string& error,
                                       std::int32_t dc_id) {
    close();
    error.clear();

    // The proxy is sampled once per connection: changing it mid-flight would
    // leave this socket speaking one protocol to a different peer.
    std::string target_address = address;
    std::uint16_t target_port = port;
    const ProxyConfig proxy = current_proxy();
    if (proxy.enabled()) {
        proxy_ = ProxyTransport::create(proxy, address, port, dc_id, error);
        if (!proxy_) {
            if (error.empty()) error = "proxy settings are invalid";
            return IoStatus::Error;
        }
        std::uint32_t proxy_ip = 0;
        if (!resolve_proxy_ipv4(proxy.host, proxy_ip, error)) {
            proxy_.reset();
            return IoStatus::Error;
        }
        char text[INET_ADDRSTRLEN]{};
        in_addr parsed{};
        parsed.s_addr = proxy_ip;
        if (inet_ntop(AF_INET, &parsed, text, sizeof(text)) == nullptr) {
            proxy_.reset();
            error = "proxy address is invalid";
            return IoStatus::Error;
        }
        target_address = text;
        target_port = proxy.port;
        proxy_handshaking_ = true;
    }

#ifdef __3DS__
    // Use the same blocking getaddrinfo/socket/connect sequence as mbedTLS,
    // but publish the in-progress descriptor so Home/sleep/exit can interrupt
    // it. The worker is always joined; it can never outlive soc:U.
    const auto state = std::make_shared<ConnectState>();
    connect_state_ = state;
    connecting_ = true;
    connect_thread_ = std::thread(connect_cancellable_fd, state, target_address,
                                  target_port);
    return IoStatus::WouldBlock;
#else
    fd_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd_ < 0) {
        error = socket_error("socket");
        return IoStatus::Error;
    }

    configure_connected_socket(fd_);

    if (!set_nonblocking(fd_, error)) {
        close();
        return IoStatus::Error;
    }

    sockaddr_in endpoint{};
    endpoint.sin_family = AF_INET;
    endpoint.sin_port = htons(target_port);
    if (inet_pton(AF_INET, target_address.c_str(), &endpoint.sin_addr) != 1) {
        error = "session has an invalid DC address";
        close();
        return IoStatus::Error;
    }

    if (connect(fd_, reinterpret_cast<sockaddr*>(&endpoint), sizeof(endpoint)) ==
        0) {
        if (proxy_handshaking_) {
            // TCP is up but the proxy still has to be negotiated; the caller
            // keeps polling exactly as for an in-progress connect.
            connecting_ = true;
            return poll_connect(error);
        }
        connected_ = true;
        return IoStatus::Complete;
    }
    if (errno == EINPROGRESS || is_would_block(errno)) {
        connecting_ = true;
        return IoStatus::WouldBlock;
    }

    error = socket_error("connect");
    close();
    return IoStatus::Error;
#endif
}

IoStatus TcpSocket::connect_blocking_ipv4(const std::string& address,
                                          std::uint16_t port,
                                          std::string& error) {
    close();
    error.clear();

#ifdef __3DS__
    // This is the same mbedTLS net wrapper used by TriCord on 3DS. It keeps
    // the connect itself blocking, which avoids relying on the raw
    // non-blocking connect/select behaviour of the console's socket shim.
    if (!connect_mbedtls_fd(address, port, fd_, error)) {
        return IoStatus::Error;
    }
    if (!set_nonblocking(fd_, error)) {
        close();
        return IoStatus::Error;
    }
#else
    fd_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd_ < 0) {
        error = socket_error("socket");
        return IoStatus::Error;
    }

    sockaddr_in endpoint{};
    endpoint.sin_family = AF_INET;
    endpoint.sin_port = htons(port);
    if (inet_pton(AF_INET, address.c_str(), &endpoint.sin_addr) != 1) {
        error = "session has an invalid DC address";
        close();
        return IoStatus::Error;
    }
    if (connect(fd_, reinterpret_cast<sockaddr*>(&endpoint), sizeof(endpoint)) !=
        0) {
        error = socket_error("connect");
        close();
        return IoStatus::Error;
    }
#endif

    configure_connected_socket(fd_);
    connected_ = true;
    return IoStatus::Complete;
}

IoStatus TcpSocket::poll_connect(std::string& error) {
    if (connected_) {
        return IoStatus::Complete;
    }
    if (!connecting_) {
        error = "socket is not connecting";
        return IoStatus::Error;
    }
    if (proxy_handshaking_ && fd_ >= 0 && !connect_state_ &&
        tcp_established_) {
        return drive_proxy_handshake(error);
    }

#ifdef __3DS__
    if (connect_state_) {
        const std::shared_ptr<ConnectState> state = connect_state_;
        int connected_fd = -1;
        std::string worker_error;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->done) {
                return IoStatus::WouldBlock;
            }
            connected_fd = state->fd;
            state->fd = -1;
            worker_error = state->error;
        }
        if (connect_thread_.joinable()) connect_thread_.join();
        connect_state_.reset();
        if (connected_fd < 0) {
            error = worker_error.empty()
                        ? "connect: mbedTLS connection failed"
                        : worker_error;
            connecting_ = false;
            return IoStatus::Error;
        }
        fd_ = connected_fd;
        if (!set_nonblocking(fd_, error)) {
            close();
            return IoStatus::Error;
        }
        configure_connected_socket(fd_);
        if (proxy_handshaking_) {
            tcp_established_ = true;
            return drive_proxy_handshake(error);
        }
        connecting_ = false;
        connected_ = true;
        return IoStatus::Complete;
    }
#endif

    if (fd_ < 0) {
        error = "socket is not connecting";
        return IoStatus::Error;
    }

    fd_set writable;
    fd_set failures;
    FD_ZERO(&writable);
    FD_ZERO(&failures);
    FD_SET(fd_, &writable);
    FD_SET(fd_, &failures);
    timeval timeout{};
    const int select_result =
        select(fd_ + 1, nullptr, &writable, &failures, &timeout);
    if (select_result == 0) {
        return IoStatus::WouldBlock;
    }
    if (select_result < 0) {
        error = socket_error("select");
        close();
        return IoStatus::Error;
    }

    int socket_status = 0;
    socklen_t size = sizeof(socket_status);
    if (getsockopt(fd_, SOL_SOCKET, SO_ERROR, &socket_status, &size) != 0) {
        error = socket_error("getsockopt");
        close();
        return IoStatus::Error;
    }
    if (socket_status != 0) {
        errno = socket_status;
        error = socket_error("connect");
        close();
        return IoStatus::Error;
    }

    if (proxy_handshaking_) {
        tcp_established_ = true;
        return drive_proxy_handshake(error);
    }
    connecting_ = false;
    connected_ = true;
    return IoStatus::Complete;
}

IoStatus TcpSocket::drive_proxy_handshake(std::string& error) {
    const IoStatus status = proxy_->handshake(fd_, error);
    if (status == IoStatus::WouldBlock) return status;
    if (status != IoStatus::Complete) {
        if (error.empty()) error = "proxy handshake failed";
        close();
        return IoStatus::Error;
    }
    proxy_handshaking_ = false;
    connecting_ = false;
    connected_ = true;
    return IoStatus::Complete;
}

IoStatus TcpSocket::send_some(const std::uint8_t* data, std::size_t size,
                              std::size_t& sent, std::string& error) {
    sent = 0;
    if (!connected_ || fd_ < 0) {
        error = "socket is not connected";
        return IoStatus::Error;
    }
    if (proxy_) {
        const IoStatus status = proxy_->send(fd_, data, size, sent, error);
        if (status == IoStatus::Closed || status == IoStatus::Error) close();
        return status;
    }
    if (size == 0) {
        return IoStatus::Complete;
    }

    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif
    const ssize_t result = send(fd_, data, size, flags);
    if (result > 0) {
        sent = static_cast<std::size_t>(result);
        return IoStatus::Complete;
    }
    if (result == 0) {
        close();
        return IoStatus::Closed;
    }
    if (is_would_block(errno)) {
        return IoStatus::WouldBlock;
    }
    error = socket_error("send");
    close();
    return IoStatus::Error;
}

IoStatus TcpSocket::receive_some(std::vector<std::uint8_t>& destination,
                                 std::string& error) {
    if (!connected_ || fd_ < 0) {
        error = "socket is not connected";
        return IoStatus::Error;
    }
    if (proxy_) {
        const IoStatus status = proxy_->receive(fd_, destination, error);
        if (status == IoStatus::Closed || status == IoStatus::Error) close();
        return status;
    }

    std::array<std::uint8_t, 4096> buffer{};
    const ssize_t result = recv(fd_, buffer.data(), buffer.size(), 0);
    if (result > 0) {
        destination.insert(destination.end(), buffer.begin(),
                           buffer.begin() + result);
        return IoStatus::Complete;
    }
    if (result == 0) {
        close();
        return IoStatus::Closed;
    }
    if (is_would_block(errno)) {
        return IoStatus::WouldBlock;
    }
    error = socket_error("recv");
    close();
    return IoStatus::Error;
}

bool TcpSocket::connected() const { return connected_; }

bool TcpSocket::open() const { return fd_ >= 0; }

void TcpSocket::close() {
#ifdef __3DS__
    if (connect_state_) {
        const std::shared_ptr<ConnectState> state = connect_state_;
        int connecting_fd = -1;
        int ready_fd = -1;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->cancelled = true;
            connecting_fd = state->connecting_fd;
            state->connecting_fd = -1;
            ready_fd = state->fd;
            state->fd = -1;
        }
        if (connecting_fd >= 0) {
            (void)shutdown(connecting_fd, SHUT_RDWR);
            ::close(connecting_fd);
        }
        if (ready_fd >= 0) ::close(ready_fd);
        if (connect_thread_.joinable()) connect_thread_.join();
        connect_state_.reset();
    }
    if (connect_thread_.joinable()) connect_thread_.join();
#endif
    if (fd_ >= 0) {
        ::close(fd_);
    }
    fd_ = -1;
    connecting_ = false;
    connected_ = false;
    proxy_.reset();
    proxy_handshaking_ = false;
    tcp_established_ = false;
}

bool secure_random(std::uint8_t* output, std::size_t size) {
    if (output == nullptr && size != 0) {
        return false;
    }
#ifdef __3DS__
    return R_SUCCEEDED(PS_GenerateRandomBytes(output, size));
#elif defined(__SWITCH__)
    // Must not fall through to the std::random_device path below. That path is
    // correct on a desktop, where random_device is a real entropy source, but
    // libstdc++ on newlib has no such source and is permitted to degrade it to
    // a deterministic engine — silently, and with a fixed seed. Everything here
    // is security-critical: session ids, message nonces, DH secrets. libnx's
    // randomGet is a CSPRNG seeded by the kernel and needs no initialization.
    randomGet(output, size);
    return true;
#else
    std::random_device generator;
    for (std::size_t index = 0; index < size; ++index) {
        output[index] = static_cast<std::uint8_t>(generator());
    }
    return true;
#endif
}

std::int64_t unix_time_microseconds() {
#ifdef __3DS__
    return raw_unix_time_microseconds() +
           g_clock_offset_microseconds.load(std::memory_order_relaxed);
#else
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::microseconds>(now).count();
#endif
}

std::int64_t monotonic_time_microseconds() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::microseconds>(now).count();
}

}  // namespace tg3ds::platform
