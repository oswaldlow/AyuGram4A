#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>

#include "tg3ds/calls/device.hpp"
#include "tg3ds/calls/dh.hpp"
#include "tg3ds/calls/peer.hpp"
#include "tg3ds/calls/socket.hpp"
#include "tg3ds/calls/worker.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/platform/slow_trace.hpp"
#ifdef __3DS__
#include <3ds.h>
#else
#include <chrono>
#include <thread>
#endif

namespace tg3ds::calls {
struct CallWorker::Impl {
    enum class Kind { Generate, Finish, Media, Signal };
    struct Command {
        Kind kind;
        DhConfig dh;
        Bytes data, commitment;
        bool verify = false;
        std::int64_t fingerprint = 0;
        std::vector<RelayEndpoint> relays;
    };
    mutable std::mutex mutex;
    std::deque<Command> commands;
    std::deque<WorkerEvent> events;
    WorkerStatus status;
    std::atomic<bool> stopping{false}, finished{false}, muted{false};
    bool caller = false, launched = false;
#ifdef __3DS__
    Thread thread = nullptr;
    s32 media_priority = 0x2f;
    int created_core = 0;
#else
    std::thread thread;
#endif
    explicit Impl(bool out) : caller(out) {
#ifdef __3DS__
        s32 ui_priority = 0x30;
        if (R_SUCCEEDED(svcGetThreadPriority(&ui_priority, CUR_THREAD_HANDLE)))
            media_priority = std::max<s32>(0x19, ui_priority - 1);
        // A New 3DS spare core (threadCreate core 2) was tried on 2026-09-06:
        // the Azahar media fixture then stalled intermittently right after the
        // worker started, so the media thread stays on the default core until
        // that is understood. created_core is reported as call/worker-core.
        thread = threadCreate([](void* p) { static_cast<Impl*>(p)->run(); }, this, 128 * 1024, 0x30,
                              -2, false);
        created_core = 0;
        launched = thread != nullptr;
#else
        thread = std::thread([this] { run(); });
        launched = true;
#endif
        if (!launched) finished.store(true, std::memory_order_release);
    }
    ~Impl() {
        stopping.store(true, std::memory_order_release);
#ifdef __3DS__
        if (thread) {
            threadJoin(thread, UINT64_MAX);
            threadFree(thread);
        }
#else
        if (thread.joinable()) thread.join();
#endif
    }
    bool enqueue(Command command) {
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping.load() || finished.load() || commands.size() >= 16) return false;
        std::size_t size = command.data.size();
        for (const auto& c : commands) size += c.data.size();
        if (size > 64 * 1024) return false;
        commands.push_back(std::move(command));
        return true;
    }
    void emit(WorkerEvent event) {
        if (stopping.load()) return;
        std::lock_guard<std::mutex> lock(mutex);
        if (events.size() >= 32) {
            stopping.store(true);
            return;
        }
        events.push_back(std::move(event));
    }
    void fail(const std::string& error) {
        platform::record_diagnostic_event(("call/worker-failed " + error).c_str());
        WorkerEvent e;
        e.kind = WorkerEventKind::Failed;
        e.error = error;
        emit(std::move(e));
        stopping.store(true);
    }
    bool socket_result(const char* stage, int result, int error_number) {
        // Capture SOC's reply before tracing can make another service call.
#ifdef __3DS__
        const auto ipc_result = static_cast<std::int32_t>(getThreadCommandBuffer()[1]);
        const auto socket_result = static_cast<std::int32_t>(getThreadCommandBuffer()[2]);
#endif
        platform::record_diagnostic_event(stage, result);
        if (result >= 0) return true;
        platform::record_diagnostic_event("call/socket-errno", error_number);
#ifdef __3DS__
        platform::record_diagnostic_event("call/socket-ipc-result", ipc_result);
        platform::record_diagnostic_event("call/socket-service-result", socket_result);
#endif
        fail(std::string(stage + 5) + " failed (errno " + std::to_string(error_number) + ")");
        return false;
    }
    static void sleep(bool capture_pending) {
#ifdef __3DS__
        svcSleepThread(capture_pending ? 0 : 2000000);
#else
        if (capture_pending)
            std::this_thread::yield();
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
#endif
    }
    void run() {
        // Destruct these before publishing finished: the UI must not start a
        // second microphone owner while the previous one releases hardware.
        platform::record_diagnostic_event("call/worker-start");
        {
#ifdef __3DS__
            const int core = created_core;
#else
            const int core = 0;
#endif
            platform::record_diagnostic_event("call/worker-core", core);
            std::lock_guard<std::mutex> lock(mutex);
            status.core = core;
        }
        execute();
        platform::record_diagnostic_event("call/worker-exit");
        finished.store(true, std::memory_order_release);
    }
    void execute() {
        DhExchange dh;
        Key key{};
        bool has_key = false, generated = false;
        Bytes caller_public;
        struct Wipe {
            Key& key;
            ~Wipe() { erase_secret(key.data(), key.size()); }
        } wipe{key};
        std::unique_ptr<CallPeer> peer;
        std::unique_ptr<CallDevice> device;
        struct Socket {
            int fd = -1;
            ~Socket() {
                if (fd >= 0) close(fd);
            }
        } socket;
        std::vector<sockaddr_in> addresses;
        std::deque<Bytes> early_signals;
        bool connected_notified = false;
        std::uint64_t last_pump_end = 0, next_diagnostics = 0, audio_open_us = 0;
        std::uint32_t first_capture_ms = 0, first_encode_ms = 0, first_rtp_ms = 0,
                      first_output_ms = 0;
        std::uint32_t udp_sent = 0, udp_dropped = 0, catchup_pumps = 0;
        const auto report_audio = [&] {
            if (!peer || !device) return;
            const auto a = peer->audio_stats();
            const auto d = device->stats();
            char line[112];
            std::snprintf(
                line, sizeof(line), "call/rx recv=%lu plc=%lu late=%lu bad=%lu out=%lu outms=%lu",
                (unsigned long)a.received, (unsigned long)a.concealed, (unsigned long)a.late,
                (unsigned long)a.invalid, (unsigned long)a.outages, (unsigned long)a.outage_ms);
            platform::record_diagnostic_event(line);
            const auto ir = device->echo_profile();
            std::snprintf(line, sizeof(line),
                          "call/aec-ir valid=%u peak_ms=%u e512=%u e1024=%u e2048=%u e4096=%u",
                          unsigned(ir.valid), ir.peak_ms, ir.energy_permille[0],
                          ir.energy_permille[1], ir.energy_permille[2], ir.energy_permille[3]);
            platform::record_diagnostic_event(line);
            std::snprintf(line, sizeof(line), "call/queue ms=%lu max=%lu trim=%lu events=%lu",
                          (unsigned long)a.queued_ms, (unsigned long)a.max_queued_ms,
                          (unsigned long)a.trimmed_packets, (unsigned long)a.trim_events);
            platform::record_diagnostic_event(line);
            std::snprintf(line, sizeof(line),
                          "call/device in=%lu out=%lu dry=%lu reset=%lu micmax=%lu catchup=%lu "
                          "lostms=%lu",
                          (unsigned long)d.captured, (unsigned long)d.played,
                          (unsigned long)d.underruns, (unsigned long)d.capture_resets,
                          (unsigned long)d.max_capture_queue_ms, (unsigned long)catchup_pumps,
                          (unsigned long)(std::uint64_t(d.reset_samples) * 1000 / 16364));
            platform::record_diagnostic_event(line);
            std::snprintf(line, sizeof(line), "call/rxdur 20=%lu 40=%lu 60=%lu 120=%lu other=%lu",
                          (unsigned long)a.duration_20, (unsigned long)a.duration_40,
                          (unsigned long)a.duration_60, (unsigned long)a.duration_120,
                          (unsigned long)a.duration_other);
            platform::record_diagnostic_event(line);
            std::snprintf(line, sizeof(line),
                          "call/timeline capture=%lu encode=%lu rtp=%lu output=%lu",
                          (unsigned long)first_capture_ms, (unsigned long)first_encode_ms,
                          (unsigned long)first_rtp_ms, (unsigned long)first_output_ms);
            platform::record_diagnostic_event(line);
            std::snprintf(line, sizeof(line), "call/udp-out sent=%lu dropped=%lu",
                          (unsigned long)udp_sent, (unsigned long)udp_dropped);
            platform::record_diagnostic_event(line);
            const auto n = peer->network_stats();
            std::snprintf(line, sizeof(line),
                          "call/net udp=%lu wrap=%lu stun=%lu reject=%lu alt=%lu badwire=%lu",
                          (unsigned long)n.datagrams, (unsigned long)n.unwrapped,
                          (unsigned long)n.stun, (unsigned long)n.stun_rejected,
                          (unsigned long)n.alternate_path, (unsigned long)n.wire_rejected);
            platform::record_diagnostic_event(line);
            std::snprintf(
                line, sizeof(line),
                "call/media ok=%lu rtp=%lu rtcp=%lu states=%lu paths=%lu mute=%u peak=%lu tx=%lu",
                (unsigned long)n.transport, (unsigned long)n.rtp, (unsigned long)n.rtcp,
                (unsigned long)n.states, (unsigned long)n.path_changes, peer->remote_muted(),
                (unsigned long)d.output_peak, (unsigned long)a.sent);
            platform::record_diagnostic_event(line);
        };
        while (!stopping.load(std::memory_order_acquire)) {
            for (unsigned i = 0; i < 4 && !stopping.load(); ++i) {
                Command c;
                bool have = false;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (!commands.empty()) {
                        c = std::move(commands.front());
                        commands.pop_front();
                        have = true;
                    }
                }
                if (!have) break;
                std::string error;
                if (c.kind == Kind::Generate) {
                    platform::record_diagnostic_event("call/dh-start");
                    if (generated || !dh.generate(c.dh.generator, c.dh.prime, c.dh.random, error)) {
                        fail(error.empty() ? "Duplicate call key request" : error);
                        break;
                    }
                    platform::record_diagnostic_event("call/dh-ready");
                    generated = true;
                    WorkerEvent e;
                    e.kind = WorkerEventKind::PublicKey;
                    e.data = dh.public_value();
                    e.digest = dh.commitment();
                    emit(std::move(e));
                } else if (c.kind == Kind::Finish) {
                    if (!generated || has_key) {
                        fail("Unexpected call key confirmation");
                        break;
                    }
                    if (!caller) {
                        mtproto::Sha256Digest hash{};
                        if (c.commitment.size() != 32 ||
                            !mtproto::sha256_digest(c.data.data(), c.data.size(), hash) ||
                            !constant_equal(hash.data(), c.commitment.data(), 32)) {
                            fail("Call key commitment mismatch");
                            break;
                        }
                    }
                    std::int64_t fingerprint = 0;
                    if (!dh.finish(c.data, key, fingerprint, error)) {
                        fail(error);
                        break;
                    }
                    if (c.verify && fingerprint != c.fingerprint) {
                        fail("Call key fingerprint mismatch");
                        break;
                    }
                    caller_public = caller ? dh.public_value() : c.data;
                    WorkerEvent e;
                    e.kind = WorkerEventKind::SharedKey;
                    e.fingerprint = fingerprint;
                    if (!call_verification(key, caller_public, e.digest)) {
                        fail("Call key verification failed");
                        break;
                    }
                    has_key = true;
                    emit(std::move(e));
                } else if (c.kind == Kind::Media) {
                    if (!has_key || peer) {
                        fail("Unexpected call media start");
                        break;
                    }
                    std::vector<RelayEndpoint> relays;
                    for (auto& relay : c.relays) {
                        sockaddr_in address{};
                        address.sin_family = AF_INET;
                        address.sin_port = htons(relay.port);
                        if (!relay.tcp && relay.port && relay.server_id &&
                            inet_pton(AF_INET, relay.ip.c_str(), &address.sin_addr) == 1) {
                            addresses.push_back(address);
                            relays.push_back(std::move(relay));
                        }
                    }
                    platform::record_diagnostic_event("call/ipv4-relays", relays.size());
                    if (relays.empty()) {
                        fail("No supported Telegram audio relay");
                        break;
                    }
                    std::array<std::uint8_t, 64> random{};
                    if (!platform::secure_random(random.data(), random.size())) {
                        fail("Call random source unavailable");
                        break;
                    }
                    std::uint32_t tag = 0;
                    std::uint64_t tie = 0;
                    std::memcpy(&tag, random.data(), 4);
                    std::memcpy(&tie, random.data() + 4, 8);
                    if (!tag || !tie) {
                        fail("Call random identity unavailable");
                        break;
                    }
                    IceParameters ice;
                    static constexpr char alphabet[] =
                        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+/";
                    for (unsigned i = 12; i < 20; ++i) ice.ufrag += alphabet[random[i] & 63];
                    for (unsigned i = 20; i < 52; ++i) ice.password += alphabet[random[i] & 63];
                    errno = 0;
                    socket.fd = ::socket(AF_INET, SOCK_DGRAM, 0);
                    if (!socket_result("call/udp-create", socket.fd, errno)) break;
                    std::uint32_t port_seed = 0;
                    std::memcpy(&port_seed, random.data() + 52, sizeof(port_seed));
                    const auto bound = bind_call_udp(socket.fd, port_seed);
                    if (!socket_result("call/udp-bind", bound.result, bound.error)) break;
                    platform::record_diagnostic_event("call/udp-port", bound.port);
                    platform::record_diagnostic_event("call/udp-bind-attempts", bound.attempts);
                    errno = 0;
                    const int nonblocking = fcntl(socket.fd, F_SETFL, O_NONBLOCK);
                    if (!socket_result("call/udp-nonblocking", nonblocking, errno)) break;
                    platform::record_diagnostic_event("call/udp-open");
#ifdef __3DS__
                    // Only real-time media preempts rendering. Keep expensive
                    // DH setup at its original background priority.
                    const auto priority_result =
                        svcSetThreadPriority(CUR_THREAD_HANDLE, media_priority);
                    platform::record_diagnostic_event("call/media-priority-result",
                                                      priority_result);
                    s32 actual_priority = 0;
                    if (R_SUCCEEDED(svcGetThreadPriority(&actual_priority, CUR_THREAD_HANDLE)))
                        platform::record_diagnostic_event("call/media-priority", actual_priority);
#endif
                    peer = std::make_unique<CallPeer>(key, caller, std::move(relays),
                                                      std::move(ice), tag, tie);
                    if (!peer->start(platform::monotonic_time_microseconds() / 1000)) {
                        fail(peer->error());
                        break;
                    }
                    for (const auto& signal : early_signals)
                        (void)peer->receive_signaling(
                            signal, platform::monotonic_time_microseconds() / 1000);
                    early_signals.clear();
                    // Codec construction and initial signaling may be slow on
                    // a cold start. Finish them before opening the microphone
                    // so the first media pump sees only fresh captured audio.
                    device = std::make_unique<CallDevice>();
                    if (!device->open(error)) {
                        fail(error);
                        break;
                    }
                    platform::record_diagnostic_event("call/audio-open");
                    audio_open_us = platform::monotonic_time_microseconds();
                } else if (c.kind == Kind::Signal) {
                    if (peer)
                        (void)peer->receive_signaling(
                            c.data, platform::monotonic_time_microseconds() / 1000);
                    else if (early_signals.size() < 8)
                        early_signals.push_back(std::move(c.data));
                    else {
                        fail("Too much early call signaling");
                        break;
                    }
                }
            }
            if (peer && !stopping.load()) {
                const auto begin = platform::monotonic_time_microseconds(), now = begin / 1000;
                if (last_pump_end)
                    platform::record_performance_sample("call/loop-gap", begin - last_pump_end);
                for (unsigned i = 0; i < 16; ++i) {
                    fd_set set;
                    FD_ZERO(&set);
                    FD_SET(socket.fd, &set);
                    timeval timeout{};
                    const int available = select(socket.fd + 1, &set, nullptr, nullptr, &timeout);
                    if (available <= 0) break;
                    std::array<std::uint8_t, 2048> data{};
                    sockaddr_in from{};
                    socklen_t size = sizeof(from);
                    const auto n = recvfrom(socket.fd, data.data(), data.size(), 0,
                                            reinterpret_cast<sockaddr*>(&from), &size);
                    if (n < 0) {
                        if (errno != EAGAIN && errno != EWOULDBLOCK) fail("Call receive failed");
                        break;
                    }
                    for (std::size_t route = 0; route < addresses.size(); ++route)
                        if (from.sin_addr.s_addr == addresses[route].sin_addr.s_addr &&
                            from.sin_port == addresses[route].sin_port) {
                            (void)peer->receive_datagram(
                                route, Bytes(data.begin(), data.begin() + n), now);
                            break;
                        }
                    if (platform::monotonic_time_microseconds() - begin > 3000) break;
                }
                platform::record_performance_sample(
                    "call/receive", platform::monotonic_time_microseconds() - begin);
                peer->tick(now);
                AudioFrame pcm{};
                // Feed the DAC before AEC/encoding. Capture can consume most of
                // a 20 ms frame on ARM and must not starve already-decoded sound.
                {
                    platform::ScopedSlowTrace trace("call/playback");
                    for (unsigned i = 0; i < 3 && device->playback_ready(); ++i) {
                        peer->play(platform::monotonic_time_microseconds() / 1000, pcm);
                        if (!device->play(pcm)) break;
                    }
                }
                const auto send_pending = [&] {
                    platform::ScopedSlowTrace trace("call/send");
                    Datagram datagram;
                    for (unsigned i = 0; i < 32 && peer->pop_datagram(datagram); ++i) {
                        const auto& dest = addresses[datagram.relay];
                        const auto n =
                            sendto(socket.fd, datagram.packet.data(), datagram.packet.size(), 0,
                                   reinterpret_cast<const sockaddr*>(&dest), sizeof(dest));
                        if (n == static_cast<ssize_t>(datagram.packet.size()))
                            ++udp_sent;
                        else
                            ++udp_dropped;
                        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                            fail("Call send failed");
                            break;
                        }
                    }
                };
                send_pending();
                // One capture per pump: two AEC/encode passes can starve NDSP on hardware.
                for (unsigned i = 0; i < 1; ++i) {
                    platform::ScopedSlowTrace trace("call/capture");
                    if (!device->capture(pcm)) break;
                    peer->capture(pcm, muted.load(std::memory_order_relaxed),
                                  platform::monotonic_time_microseconds() / 1000);
                    send_pending();
                }
                erase_secret(pcm.data(), pcm.size() * sizeof(pcm[0]));
                Bytes signal;
                while (peer->pop_signaling(signal)) {
                    WorkerEvent e;
                    e.kind = WorkerEventKind::Signaling;
                    e.data = std::move(signal);
                    emit(std::move(e));
                }
                if (!peer->error().empty()) fail(peer->error());
                if (peer->connected() && !connected_notified) {
                    connected_notified = true;
                    WorkerEvent e;
                    e.kind = WorkerEventKind::Connected;
                    emit(std::move(e));
                }
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    const auto audio = peer->audio_stats();
                    const auto hardware = device->stats();
                    // Once per stage, at the end of the first observing pump.
                    // Distinguish capture/encode/receive/playout from the UI's
                    // connection label without recording anybody's speech.
                    const auto since_open = [&] {
                        return std::max<std::uint32_t>(
                            1,
                            static_cast<std::uint32_t>(
                                (platform::monotonic_time_microseconds() - audio_open_us) / 1000));
                    };
                    if (!first_capture_ms && hardware.captured) {
                        first_capture_ms = since_open();
                        platform::record_diagnostic_event("call/first-capture");
                    }
                    if (!first_encode_ms && audio.sent) {
                        first_encode_ms = since_open();
                        platform::record_diagnostic_event("call/first-encoded");
                    }
                    if (!first_rtp_ms && audio.received) {
                        first_rtp_ms = since_open();
                        platform::record_diagnostic_event("call/first-rtp");
                    }
                    if (!first_output_ms && hardware.output_peak) {
                        first_output_ms = since_open();
                        platform::record_diagnostic_event("call/first-output-pcm");
                    }
                    status.first_capture_ms = first_capture_ms;
                    status.first_encode_ms = first_encode_ms;
                    status.first_rtp_ms = first_rtp_ms;
                    status.first_output_ms = first_output_ms;
                    status.connected = peer->connected();
                    status.remote_muted = peer->remote_muted();
                    status.audio = audio;
                    status.device = hardware;
                    if (last_pump_end)
                        status.max_gap_us = std::max(
                            status.max_gap_us, static_cast<std::uint32_t>(begin - last_pump_end));
                    status.relay_id = peer->selected_relay_id();
                    status.max_pump_us = std::max(
                        status.max_pump_us, static_cast<std::uint32_t>(
                                                platform::monotonic_time_microseconds() - begin));
                }
                last_pump_end = platform::monotonic_time_microseconds();
                if (last_pump_end >= next_diagnostics) {
                    report_audio();
                    next_diagnostics = last_pump_end + 10000000;
                }
            }
            // A decoded 120 ms packet can consume much of one 20 ms MIC period.
            // Catch up by starting another complete pump, including UDP and DAC,
            // instead of sleeping while a whole capture frame is already ready.
            const bool pending = !stopping.load() && device && device->capture_ready();
            if (pending) ++catchup_pumps;
            sleep(pending);
        }
        report_audio();
    }
};
CallWorker::CallWorker(bool caller) : impl_(std::make_unique<Impl>(caller)) {}
CallWorker::~CallWorker() = default;
bool CallWorker::running() const { return impl_->launched && !impl_->finished.load(); }
bool CallWorker::generate(DhConfig config) {
    Impl::Command c;
    c.kind = Impl::Kind::Generate;
    c.dh = std::move(config);
    return impl_->enqueue(std::move(c));
}
bool CallWorker::finish(Bytes peer_public, const Bytes& commitment, bool verify,
                        std::int64_t fingerprint) {
    Impl::Command c;
    c.kind = Impl::Kind::Finish;
    c.data = std::move(peer_public);
    c.commitment = commitment;
    c.verify = verify;
    c.fingerprint = fingerprint;
    return impl_->enqueue(std::move(c));
}
bool CallWorker::start_media(std::vector<RelayEndpoint> relays) {
    if (relays.size() > 16) return false;
    Impl::Command c;
    c.kind = Impl::Kind::Media;
    c.relays = std::move(relays);
    return impl_->enqueue(std::move(c));
}
bool CallWorker::receive_signaling(Bytes data) {
    if (data.empty() || data.size() > 16384) return false;
    Impl::Command c;
    c.kind = Impl::Kind::Signal;
    c.data = std::move(data);
    return impl_->enqueue(std::move(c));
}
bool CallWorker::pop_event(WorkerEvent& event) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->events.empty()) return false;
    event = std::move(impl_->events.front());
    impl_->events.pop_front();
    return true;
}
WorkerStatus CallWorker::status() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->status;
}
void CallWorker::mute(bool muted) { impl_->muted.store(muted, std::memory_order_relaxed); }
void CallWorker::stop() { impl_->stopping.store(true, std::memory_order_release); }
bool CallWorker::done() const { return impl_->finished.load(std::memory_order_acquire); }
}  // namespace tg3ds::calls
