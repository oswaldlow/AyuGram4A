#pragma once
// Actual ARM CallWorker <-> synthetic remote peer over real localhost UDP.
// No Telegram RPC/account or external call. PCM is generated, never recorded.
#include <3ds.h>
#if __has_include(<opus/opus.h>)
#include <opus/opus.h>
#else
#include <opus.h>
#endif
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>

#include "tg3ds/calls/dh.hpp"
#include "tg3ds/calls/known_dh_prime.hpp"
#include "tg3ds/calls/peer.hpp"
#include "tg3ds/calls/socket.hpp"
#include "tg3ds/calls/worker.hpp"
#include "tg3ds/platform/network.hpp"
namespace tg3ds::ui {
inline void native_call_media_body() {
    using namespace calls;
    platform::NetworkRuntime network;
    std::string error;
    unsigned attempts = 0, datagrams = 0, captured = 0, played = 0, underruns = 0, max_gap = 0,
             rtp_in = 0, rtp_out = 0, peak = 0, capture_resets = 0, mic_max = 0;
    int worker_core = -1;
    // Official peers can send 120 ms stereo packets: their decode cost is
    // substantially higher than the previous 20 ms mono fixture.
    constexpr unsigned source_packets = 48;
    std::vector<opus_int16> tone(5760 * 2);
    for (unsigned i = 0; i < 5760; ++i) {
        tone[i * 2] = static_cast<opus_int16>(7000 * std::sin(i * 0.071));
        tone[i * 2 + 1] = static_cast<opus_int16>(6000 * std::sin(i * 0.043));
    }
    std::vector<Bytes> encoded_tone;
    {
        int codec_error = 0;
        auto* encoder = opus_encoder_create(48000, 2, OPUS_APPLICATION_VOIP, &codec_error);
        if (encoder && codec_error == OPUS_OK &&
            opus_encoder_ctl(encoder, OPUS_SET_BITRATE(32000)) == OPUS_OK) {
            for (unsigned i = 0; i < source_packets; ++i) {
                std::array<unsigned char, 1275> compressed{};
                const auto size =
                    opus_encode(encoder, tone.data(), 5760, compressed.data(), compressed.size());
                if (size <= 0) break;
                Bytes packet{0x80,
                             111,
                             static_cast<unsigned char>(i >> 8),
                             static_cast<unsigned char>(i),
                             0,
                             0,
                             0,
                             0,
                             0,
                             0,
                             0,
                             1};
                const unsigned stamp = i * 5760;
                for (unsigned j = 0; j < 4; ++j) packet[4 + j] = stamp >> ((3 - j) * 8);
                packet.insert(packet.end(), compressed.begin(), compressed.begin() + size);
                encoded_tone.push_back(std::move(packet));
            }
        }
        if (encoder) opus_encoder_destroy(encoder);
    }
    bool passed = encoded_tone.size() == source_packets && network.initialize(error);
    int sink = -1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (passed) {
        sink = socket(AF_INET, SOCK_DGRAM, 0);
        socklen_t size = sizeof(address);
        passed = sink >= 0 && bind_call_udp(sink, 42).result == 0 &&
                 getsockname(sink, reinterpret_cast<sockaddr*>(&address), &size) == 0;
        if (!passed) error = "local test sink failed";
    }
    const auto now = [] { return std::uint64_t(platform::monotonic_time_microseconds() / 1000); };
    FILE* attempt_log = std::fopen("sdmc:/3ds/telegram-3ds/qa-call-media-attempts.tsv", "w");
    FILE* packet_log = std::fopen("sdmc:/3ds/telegram-3ds/qa-call-media-timing.tsv", "w");
    if (attempt_log)
        std::fprintf(attempt_log, "attempt\tpass\tsent\treceived\tlate\tplc\ttrim\toutages\toutage_ms\tmax_queue_ms\tcapture_resets\tmic_ms\n");
    if (packet_log)
        std::fprintf(packet_log, "attempt\tevent\tms\tseq\tsource_lag_ms\treceived\tlate\tplc\ttrim\toutages\tqueue_ms\n");
    for (unsigned attempt = 0; passed && attempt < 3; ++attempt) {
        struct Timing {
            const char* event;
            std::uint64_t ms;
            unsigned seq, source_lag_ms;
            AudioStats stats;
        };
        // Buffer diagnostics in RAM; write only after the worker has stopped.
        std::vector<Timing> timings;
        timings.reserve(160);
        const auto attempt_start = now();
        AudioStats observed_audio;
        svcSetThreadPriority(CUR_THREAD_HANDLE, 0x30);
        CallWorker worker(true);
        // The synthetic phone shares this emulator CPU with the console.
        // Its lightweight prepared-packet source must not wait behind the
        // console's AEC/encoder: a real remote phone has an independent CPU.
        svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2e);
        DhExchange remote_dh;
        DhConfig config;
        config.generator = 3;
        config.prime.assign(kTelegramDhPrime.begin(), kTelegramDhPrime.end());
        config.random.assign(256, 55);
        Key key{};
        std::int64_t fingerprint = 0;
        passed = remote_dh.generate(3, config.prime, config.random, error) &&
                 worker.generate(std::move(config));
        std::unique_ptr<CallPeer> remote;
        RelayEndpoint relay;
        relay.ip = "127.0.0.1";
        relay.port = ntohs(address.sin_port);
        relay.server_id = 1;
        sockaddr_in worker_address{};
        bool have_address = false;
        unsigned received_before = 0;
        const auto deadline = now() + 15000;
        std::uint64_t active_until = 0, next_frame = 0;
        std::uint64_t event_us = 0, tick_us = 0, rx_us = 0, tx_us = 0, wait_us = 0;
        unsigned loops = 0;
        while (passed && now() < deadline && (!active_until || now() < active_until)) {
            auto stamp = platform::monotonic_time_microseconds();
            const auto split = [&](std::uint64_t& total) {
                auto next = platform::monotonic_time_microseconds();
                total += next - stamp;
                stamp = next;
            };
            ++loops;
            WorkerEvent event;
            while (worker.pop_event(event)) {
                if (event.kind == WorkerEventKind::Failed) {
                    error = event.error;
                    passed = false;
                    break;
                }
                if (event.kind == WorkerEventKind::PublicKey) {
                    passed = remote_dh.finish(event.data, key, fingerprint, error) &&
                             worker.finish(remote_dh.public_value(), {}, false, 0);
                } else if (event.kind == WorkerEventKind::SharedKey) {
                    remote = std::make_unique<CallPeer>(
                        key, false, std::vector<RelayEndpoint>{relay},
                        IceParameters{"testRemote", "testPassword012345678901234", {}}, 2222,
                        987654321);
                    passed = remote->start(now()) && worker.start_media({relay});
                } else if (event.kind == WorkerEventKind::Signaling && remote)
                    passed = remote->receive_signaling(event.data, now());
            }
            if (!passed) break;
            split(event_us);
            Bytes signal;
            if (remote) {
                while (remote->pop_signaling(signal))
                    passed = worker.receive_signaling(std::move(signal)) && passed;
                remote->tick(now());
            }
            split(tick_us);
            for (unsigned packet = 0; packet < 16; ++packet) {
                fd_set read;
                FD_ZERO(&read);
                FD_SET(sink, &read);
                timeval wait{};
                if (select(sink + 1, &read, nullptr, nullptr, &wait) <= 0) break;
                std::array<std::uint8_t, 2048> bytes{};
                socklen_t size = sizeof(worker_address);
                const auto n = recvfrom(sink, bytes.data(), bytes.size(), 0,
                                        reinterpret_cast<sockaddr*>(&worker_address), &size);
                if (n <= 0 || ntohs(worker_address.sin_port) < 49152) {
                    passed = false;
                    error = "worker UDP receive failed";
                    break;
                }
                have_address = true;
                if (n == 40 && bytes[16] == 255) {
                    ++datagrams;
                    continue;
                }
                if (remote)
                    (void)remote->receive_datagram(0, Bytes(bytes.begin(), bytes.begin() + n),
                                                   now());
            }
            split(rx_us);
            if (remote && have_address) {
                if (remote->connected() && !next_frame) next_frame = now();
                for (unsigned due = 0; due < 2 && next_frame && now() >= next_frame; ++due) {
                    // The remote phone's encoder does not consume 3DS CPU.
                    // Feed prepared RTP through the real peer encryption/socket.
                    if (received_before == encoded_tone.size()) {
                        passed = false;
                        error = "synthetic source exhausted";
                        break;
                    }
                    remote->send_audio_packet(encoded_tone[received_before], now());
                    if (timings.size() < 160)
                        timings.push_back({"send", now() - attempt_start, received_before,
                                           unsigned(now() - next_frame), worker.status().audio});
                    ++received_before;
                    // Fixed sample clock: encoding time is not added to each
                    // 120 ms period, otherwise the fake peer sends too slowly.
                    next_frame += 120;
                }
                Datagram d;
                while (remote->pop_datagram(d)) {
                    if (sendto(sink, d.packet.data(), d.packet.size(), 0,
                               reinterpret_cast<sockaddr*>(&worker_address),
                               sizeof(worker_address)) != static_cast<ssize_t>(d.packet.size())) {
                        passed = false;
                        error = "synthetic remote UDP send failed";
                        break;
                    }
                }
                // Start the sustained check only after actual incoming audio.
                if (!active_until && worker.status().audio.received > 0)
                    active_until = now() + 4000;
            }
            const auto observed = worker.status().audio;
            if (timings.size() < 160 &&
                (observed.received != observed_audio.received || observed.late != observed_audio.late ||
                 observed.concealed != observed_audio.concealed || observed.trim_events != observed_audio.trim_events))
                timings.push_back({"receive", now() - attempt_start, received_before, 0, observed});
            observed_audio = observed;
            split(tx_us);
            svcSleepThread(1000000);
            split(wait_us);
        }
        const auto status = worker.status();
        captured += status.device.captured;
        capture_resets += status.device.capture_resets;
        mic_max = std::max<unsigned>(mic_max, status.device.max_capture_queue_ms);
        played += status.device.played;
        underruns += status.device.underruns;
        max_gap = std::max<unsigned>(max_gap, status.max_gap_us);
        peak = std::max<unsigned>(peak, status.device.output_peak);
        worker_core = std::max(worker_core, status.core);
        rtp_in += status.audio.received;
        rtp_out += remote ? remote->audio_stats().received : 0;
        if (passed && (!active_until || status.audio.received < 25 || !remote ||
                       remote->audio_stats().received < 150 || status.device.output_peak < 100 ||
                       status.device.underruns > 1 || status.device.capture_resets != 0)) {
            passed = false;
            error = "bidirectional encrypted audio/decode/output failed: remote_sent=" +
                    std::to_string(received_before) + " late=" + std::to_string(status.audio.late) +
                    " plc=" + std::to_string(status.audio.concealed) +
                    " invalid=" + std::to_string(status.audio.invalid) +
                    " mic_resets=" + std::to_string(status.device.capture_resets) +
                    " loops=" + std::to_string(loops) +
                    " event_ms=" + std::to_string(event_us / 1000) +
                    " tick_ms=" + std::to_string(tick_us / 1000) +
                    " rx_ms=" + std::to_string(rx_us / 1000) +
                    " tx_ms=" + std::to_string(tx_us / 1000) +
                    " wait_ms=" + std::to_string(wait_us / 1000) +
                    " pump_us=" + std::to_string(status.max_pump_us);
        }
        worker.stop();
        const auto stop_deadline = now() + 3000;
        while (!worker.done() && now() < stop_deadline) svcSleepThread(2000000);
        if (passed && !worker.done()) {
            passed = false;
            error = "media release timed out";
        }
        if (attempt_log) {
            std::fprintf(attempt_log, "%u\t%u\t%u\t%lu\t%lu\t%lu\t%lu\t%lu\t%lu\t%lu\t%lu\t%lu\n",
                         attempt + 1, unsigned(passed), received_before,
                         (unsigned long)status.audio.received, (unsigned long)status.audio.late,
                         (unsigned long)status.audio.concealed, (unsigned long)status.audio.trim_events,
                         (unsigned long)status.audio.outages, (unsigned long)status.audio.outage_ms,
                         (unsigned long)status.audio.max_queued_ms, (unsigned long)status.device.capture_resets,
                         (unsigned long)status.device.max_capture_queue_ms);
            std::fflush(attempt_log);
        }
        if (packet_log) {
            for (const auto& t : timings)
                std::fprintf(packet_log, "%u\t%s\t%llu\t%u\t%u\t%lu\t%lu\t%lu\t%lu\t%lu\t%lu\n",
                             attempt + 1, t.event, (unsigned long long)t.ms, t.seq, t.source_lag_ms,
                             (unsigned long)t.stats.received, (unsigned long)t.stats.late,
                             (unsigned long)t.stats.concealed, (unsigned long)t.stats.trim_events,
                             (unsigned long)t.stats.outages, (unsigned long)t.stats.queued_ms);
            std::fflush(packet_log);
        }
        erase_secret(key.data(), key.size());
        if (passed) ++attempts;
    }
    if (attempt_log) std::fclose(attempt_log);
    if (packet_log) std::fclose(packet_log);
    if (sink >= 0) close(sink);
    if (FILE* f = std::fopen("sdmc:/3ds/telegram-3ds/qa-call-media.tsv", "w")) {
        std::fprintf(f,
                     "pass\tattempts\tdatagrams\tcaptured\tplayed\tunderruns\tmax_gap_us\trtp_"
                     "in\trtp_out\tpeak\tcapture_resets\tmic_max_ms\tworker_core\tdetail\n%u\t%u\t%"
                     "u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%d\t%s\n",
                     passed, attempts, datagrams, captured, played, underruns, max_gap, rtp_in,
                     rtp_out, peak, capture_resets, mic_max, worker_core, error.c_str());
        std::fclose(f);
    }
}
inline void native_call_media() {
    // The synthetic remote performs DH/Opus too. Keep that test peer off the
    // UI stack, exactly as production keeps DH and media on a worker stack.
    Thread test =
        threadCreate([](void*) { native_call_media_body(); }, nullptr, 256 * 1024, 0x30, -2, false);
    if (test) {
        threadJoin(test, U64_MAX);
        threadFree(test);
    }
}
}  // namespace tg3ds::ui
