#include <3ds.h>
#include <opus.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#include "tg3ds/calls/device.hpp"
#include "tg3ds/calls/dh.hpp"
#include "tg3ds/calls/known_dh_prime.hpp"
#include "tg3ds/calls/worker.hpp"

using namespace tg3ds::calls;
namespace {
std::atomic<std::int64_t> virtual_us{0};
std::int64_t sampling_started_us = 0;
std::atomic<bool> sampling{false};
std::atomic<unsigned> opus_opens{0};
std::int64_t ndsp_delay_us = 0, opus_delay_us = 0;
unsigned starts = 0, stops = 0, ndsp_exits = 0;
bool fail_ndsp = false, fail_mic = false, realtime = false;
std::int64_t clock_us() {
    const auto real = realtime ? std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() : 0;
    return virtual_us.load() + real;
}
void reset() {
    assert(!sampling.load());
    virtual_us = 0;
    sampling_started_us = 0;
    ndsp_delay_us = opus_delay_us = 0;
    starts = stops = ndsp_exits = 0;
    opus_opens = 0;
    fail_ndsp = fail_mic = realtime = false;
}
WorkerEvent await_event(CallWorker& worker, WorkerEventKind kind) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        WorkerEvent event;
        while (worker.pop_event(event)) {
            assert(event.kind != WorkerEventKind::Failed);
            if (event.kind == kind) return event;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(false && "worker initialization timed out");
    return {};
}
void slow_output() {
    reset();
    ndsp_delay_us = 180000;
    {
        CallDevice device;
        std::string error;
        assert(device.open(error));
        virtual_us += 22000;
        AudioFrame frame{};
        const bool captured = device.capture(frame);
        const auto stats = device.stats();
        std::cout << "slow NDSP: captured=" << captured << " resets=" << stats.capture_resets
                  << " queued_ms=" << stats.max_capture_queue_ms << std::endl;
        assert(captured && stats.capture_resets == 0 && stats.max_capture_queue_ms == 21);
    }
    assert(starts == 1 && stops == 1 && ndsp_exits == 1);
    std::cout << "PASS slow NDSP initialization does not record stale input\n";
}
void cleanup_failures() {
    reset();
    fail_ndsp = true;
    {
        CallDevice device;
        std::string error;
        assert(!device.open(error));
        assert(error == "Call audio output unavailable");
    }
    assert(starts == 0 && stops == 0 && ndsp_exits == 0);
    reset();
    fail_mic = true;
    {
        CallDevice device;
        std::string error;
        assert(!device.open(error));
        assert(error == "Could not start the microphone");
    }
    assert(starts == 1 && stops == 0 && ndsp_exits == 1);
    std::cout << "PASS failed output never starts MIC; failed MIC releases ready output\n";
}
void slow_peer() {
    reset();
    realtime = true;
    // Inject only codec preparation latency here: a device-only fix must fail.
    opus_delay_us = 180000;
    int sink = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(sink >= 0 && bind(sink, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    socklen_t size = sizeof(address);
    assert(getsockname(sink, reinterpret_cast<sockaddr*>(&address), &size) == 0);
    {
        DhConfig config;
        config.generator = 3;
        config.prime.assign(kTelegramDhPrime.begin(), kTelegramDhPrime.end());
        config.random.assign(256, 55);
        DhExchange remote;
        std::string error;
        assert(remote.generate(config.generator, config.prime, config.random, error));
        CallWorker worker(true);
        assert(worker.generate(std::move(config)));
        (void)await_event(worker, WorkerEventKind::PublicKey);
        assert(worker.finish(remote.public_value(), {}, false, 0));
        (void)await_event(worker, WorkerEventKind::SharedKey);
        RelayEndpoint relay;
        relay.ip = "127.0.0.1";
        relay.port = ntohs(address.sin_port);
        relay.server_id = 1;
        assert(worker.start_media({relay}));
        WorkerStatus status;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        do {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            status = worker.status();
        } while (status.device.captured < 2 && std::chrono::steady_clock::now() < deadline);
        worker.stop();
        while (!worker.done() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        assert(worker.done());
        std::cout << "slow peer: captured=" << status.device.captured
                  << " resets=" << status.device.capture_resets
                  << " queued_ms=" << status.device.max_capture_queue_ms << std::endl;
        assert(opus_opens == 1 && status.device.captured >= 2);
        assert(status.device.capture_resets == 0 && status.device.max_capture_queue_ms < 98);
    }
    close(sink);
    assert(starts == 1 && stops == 1 && ndsp_exits == 1);
    std::cout << "PASS real worker prepares codec/peer before microphone capture\n";
}
}  // namespace

// Hardware boundary only. Production CallDevice, CallWorker, CallPeer, crypto,
// DH, resampler, AEC and Opus remain under test, with localhost UDP only.
void* linearAlloc(std::size_t size) { return std::malloc(size); }
void linearFree(void* p) { std::free(p); }
Result micInit(void*, u32) { return 0; }
void micExit() {}
u32 micGetSampleDataSize() { return 0xff00; }
u32 micGetLastSampleOffset() {
    const auto samples = (clock_us() - sampling_started_us) * 16364 / 1000000;
    return static_cast<u32>(samples * 2 % micGetSampleDataSize());
}
Result MICU_SetPower(bool) { return 0; }
Result MICU_SetGain(int) { return 0; }
Result MICU_SetClamp(bool) { return 0; }
Result MICU_StartSampling(int, int, u32, u32, bool) {
    ++starts;
    if (fail_mic) return -1;
    sampling_started_us = clock_us();
    sampling = true;
    return 0;
}
void MICU_StopSampling() { ++stops; sampling = false; }
Result ndspInit() { virtual_us += ndsp_delay_us; return fail_ndsp ? -1 : 0; }
void ndspExit() { ++ndsp_exits; }
void ndspChnReset(int) {}
void ndspChnSetInterp(int, int) {}
void ndspChnSetRate(int, float) {}
void ndspChnSetFormat(int, int) {}
void ndspChnSetMix(int, const float*) {}
void ndspChnWaveBufClear(int) {}
void ndspChnWaveBufAdd(int, ndspWaveBuf*) {}
void DSP_FlushDataCache(const void*, u32) {}
extern "C" OpusEncoder* delayed_opus_encoder_create(opus_int32 fs, int channels, int app,
                                                      int* error) {
    ++opus_opens;
    virtual_us += opus_delay_us;
    return opus_encoder_create(fs, channels, app, error);
}
int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "all";
    if (mode == "all" || mode == "device") slow_output();
    if (mode == "all" || mode == "cleanup") cleanup_failures();
    if (mode == "all" || mode == "worker") slow_peer();
}
