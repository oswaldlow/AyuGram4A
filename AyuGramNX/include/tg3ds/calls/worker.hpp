#pragma once
#include <memory>

#include "tg3ds/calls/api.hpp"
#include "tg3ds/calls/audio.hpp"
#include "tg3ds/calls/device.hpp"
namespace tg3ds::calls {
enum class WorkerEventKind { PublicKey, SharedKey, Signaling, Connected, Failed };
struct WorkerEvent {
    WorkerEventKind kind = WorkerEventKind::Failed;
    Bytes data;
    mtproto::Sha256Digest digest{};
    std::int64_t fingerprint = 0;
    std::string error;
};
struct WorkerStatus {
    bool connected = false, remote_muted = false;
    AudioStats audio;
    DeviceAudioStats device;
    std::int64_t relay_id = 0;
    std::uint32_t max_pump_us = 0, max_gap_us = 0;
    // Milliseconds after audio-open of the first capture/encode/accepted RTP/
    // nonzero output, kept here because one-shot trace events can be dropped.
    std::uint32_t first_capture_ms = 0, first_encode_ms = 0, first_rtp_ms = 0, first_output_ms = 0;
    // CPU core the media thread runs on (New 3DS: 2 when available).
    int core = -1;
};
class CallWorker {
   public:
    explicit CallWorker(bool caller);
    ~CallWorker();
    bool running() const;
    bool generate(DhConfig config);
    bool finish(Bytes peer_public, const Bytes& caller_commitment, bool verify_fingerprint,
                std::int64_t fingerprint);
    bool start_media(std::vector<RelayEndpoint> relays);
    bool receive_signaling(Bytes data);
    bool pop_event(WorkerEvent& event);
    WorkerStatus status() const;
    void mute(bool muted);
    void stop();
    bool done() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace tg3ds::calls
