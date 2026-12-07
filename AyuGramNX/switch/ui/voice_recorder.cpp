// Sporegram — recording a voice message on the console.
//
// This is the Switch half of `tg3ds/ui/voice_recorder.hpp`. Everything below
// the microphone is AAhead's own arrangement and is kept identical, because it
// is what the send path verifies: Opus in an Ogg container, a 5-bit waveform
// for the preview, and an md5 of the finished file. `send_voice_to_selected`
// refuses anything whose mime is not audio/ogg, whose duration is outside
// 1..600 seconds, whose waveform is empty or longer than 63 bytes, or whose
// checksum does not match — so none of those are details to improvise.
//
// What differs is the capture. The 3DS reads a circular buffer the MIC service
// fills at about 16.36 kHz and resamples it down to the encoder's 16 kHz. This
// console has no such service and no built-in microphone at all: `audin` hands
// out 48 kHz stereo in buffers the caller owns, and the sound comes from a
// headset in the jack or a USB microphone. Nothing is resampled here — the
// encoder runs at 48 kHz, which is Opus's own rate and what the other clients
// send anyway. Stereo is folded to mono by averaging the pair, because a voice
// message is mono and two channels of the same room are not worth the bytes.

#include "tg3ds/ui/voice_recorder.hpp"

#include <switch.h>

#include <mbedtls/md5.h>
#include <ogg/ogg.h>
#include <opus/opus.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <malloc.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>

#include "tg3ds/app/voice_note.hpp"

namespace tg3ds::ui {
namespace {

// Opus's own rate. A 20 ms frame is 960 samples at 48 kHz, which is also the
// granule step an Ogg Opus stream counts in — the two being the same number is
// why nothing here converts between them.
constexpr int kEncodeRate = 48000;
constexpr int kFrameSamples = kEncodeRate / 50;
constexpr int kBitrate = 24000;
constexpr std::uint64_t kMinimumDurationMs = 1000;
constexpr int kMaximumFramesPerPump = 8;
constexpr std::size_t kMaximumPacketBytes = 1500;

// Four buffers of 16 KiB: at 48 kHz stereo that is about 85 ms each, so the
// worker can fall a third of a second behind without the service running out
// of buffers to fill. `audin` requires both the address and the size to be
// aligned to 0x1000.
constexpr int kCaptureBuffers = 4;
constexpr std::size_t kCaptureBufferBytes = 0x4000;
// A recording cannot outrun the send path's own ceiling, and a queue growing
// without bound would be a memory leak with a stop button.
constexpr std::size_t kMaximumQueuedSamples = kEncodeRate * 2;

const char* const kVoiceFolder = "sdmc:/switch/ayugram-nx/voice";
const char* const kVoicePrefix = "sdmc:/switch/ayugram-nx/voice/";

enum class CaptureResult {
    NoData,
    Encoded,
    Error,
};

char hex_digit(std::uint8_t value) {
    return static_cast<char>(value < 10 ? '0' + value : 'a' + value - 10);
}

void put_u16_le(std::uint8_t* output, std::uint16_t value) {
    output[0] = static_cast<std::uint8_t>(value);
    output[1] = static_cast<std::uint8_t>(value >> 8U);
}

void put_u32_le(std::uint8_t* output, std::uint32_t value) {
    for (unsigned index = 0; index < 4; ++index) {
        output[index] = static_cast<std::uint8_t>(value >> (index * 8U));
    }
}

struct Recorder {
    std::atomic<bool> active{false};
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> finish_requested{false};
    std::atomic<bool> worker_done{false};
    std::thread worker;
    std::string worker_error;
    VoiceRecordingResult worker_result;

    bool audin_initialized = false;
    bool audin_started = false;
    bool stream_initialized = false;
    bool md5_initialized = false;

    std::array<AudioInBuffer, kCaptureBuffers> capture{};
    std::array<void*, kCaptureBuffers> capture_memory{};
    // What the device actually gave us, rather than what the header promises.
    std::uint32_t device_rate = kEncodeRate;
    std::uint32_t device_channels = 2;
    std::atomic<std::uint64_t> captured_samples{0};
    // Mono 16-bit samples waiting to become 20 ms frames.
    std::deque<std::int16_t> pcm;
    // Left over from resampling when the device is not at 48 kHz.
    float resample_position = 0.0f;

    OpusEncoder* encoder = nullptr;
    opus_int32 lookahead = 0;
    ogg_stream_state stream{};
    std::ofstream output;
    mbedtls_md5_context md5{};
    std::string final_path;
    std::string temporary_path;
    std::string digest;
    std::int64_t file_bytes = 0;
    std::int64_t packet_number = 0;
    std::atomic<std::uint32_t> encoded_frames{0};
    std::atomic<std::uint8_t> level{0};
    std::array<std::uint8_t, kMaximumPacketBytes> pending_packet{};
    std::size_t pending_size = 0;
    ogg_int64_t pending_granule = 0;
    std::vector<std::uint16_t> peaks;

    void join_worker() {
        if (!worker.joinable()) return;
        worker.join();
    }

    void stop_worker() {
        if (!worker.joinable()) return;
        stop_requested.store(true, std::memory_order_release);
        join_worker();
    }

    void release_hardware() {
        if (audin_started) {
            (void)audinStopAudioIn();
            audin_started = false;
        }
        if (audin_initialized) {
            audinExit();
            audin_initialized = false;
        }
        if (encoder != nullptr) {
            opus_encoder_destroy(encoder);
            encoder = nullptr;
        }
        for (void*& memory : capture_memory) {
            if (memory == nullptr) continue;
            free(memory);
            memory = nullptr;
        }
        capture = {};
    }

    void reset(bool remove_files) {
        stop_worker();
        release_hardware();
        if (stream_initialized) {
            ogg_stream_clear(&stream);
            stream_initialized = false;
        }
        if (output.is_open()) output.close();
        if (md5_initialized) {
            mbedtls_md5_free(&md5);
            md5_initialized = false;
        }
        if (remove_files) {
            if (!temporary_path.empty()) {
                (void)std::remove(temporary_path.c_str());
            }
            if (!final_path.empty()) (void)std::remove(final_path.c_str());
        }
        active.store(false, std::memory_order_release);
        stop_requested.store(false, std::memory_order_relaxed);
        finish_requested.store(false, std::memory_order_relaxed);
        worker_done.store(false, std::memory_order_relaxed);
        worker_error.clear();
        worker_result = {};
        pcm.clear();
        resample_position = 0.0f;
        device_rate = kEncodeRate;
        device_channels = 2;
        captured_samples.store(0, std::memory_order_relaxed);
        lookahead = 0;
        final_path.clear();
        temporary_path.clear();
        digest.clear();
        file_bytes = 0;
        packet_number = 0;
        encoded_frames.store(0, std::memory_order_relaxed);
        level.store(0, std::memory_order_relaxed);
        pending_size = 0;
        pending_granule = 0;
        peaks.clear();
    }

    bool write_bytes(const unsigned char* data, std::size_t size) {
        if (size == 0) return true;
        output.write(reinterpret_cast<const char*>(data),
                     static_cast<std::streamsize>(size));
        if (!output || mbedtls_md5_update_ret(&md5, data, size) != 0) {
            return false;
        }
        file_bytes += static_cast<std::int64_t>(size);
        return true;
    }

    bool drain_pages(bool flush) {
        ogg_page page{};
        for (;;) {
            const int ready = flush ? ogg_stream_flush(&stream, &page)
                                    : ogg_stream_pageout(&stream, &page);
            if (ready == 0) return true;
            if (ready < 0 ||
                !write_bytes(page.header,
                             static_cast<std::size_t>(page.header_len)) ||
                !write_bytes(page.body,
                             static_cast<std::size_t>(page.body_len))) {
                return false;
            }
        }
    }

    bool queue_packet(const std::uint8_t* bytes, std::size_t size,
                      ogg_int64_t granule, bool eos) {
        ogg_packet packet{};
        packet.packet = const_cast<unsigned char*>(bytes);
        packet.bytes = static_cast<long>(size);
        packet.b_o_s = packet_number == 0 ? 1 : 0;
        packet.e_o_s = eos ? 1 : 0;
        packet.granulepos = granule;
        packet.packetno = packet_number++;
        return ogg_stream_packetin(&stream, &packet) == 0 &&
               drain_pages(false);
    }

    bool write_headers() {
        std::array<std::uint8_t, 19> head{};
        std::memcpy(head.data(), "OpusHead", 8);
        head[8] = 1;   // version
        head[9] = 1;   // channels
        // The decoder discards this many samples, counted at 48 kHz — which is
        // what the encoder's lookahead is already in, so unlike the 3DS path
        // (16 kHz) it is not multiplied by three.
        const std::uint16_t pre_skip = static_cast<std::uint16_t>(
            std::min<opus_int32>(65535, std::max<opus_int32>(0, lookahead)));
        put_u16_le(head.data() + 10, pre_skip);
        put_u32_le(head.data() + 12, kEncodeRate);
        put_u16_le(head.data() + 16, 0);
        head[18] = 0;
        if (!queue_packet(head.data(), head.size(), 0, false) ||
            !drain_pages(true)) {
            return false;
        }

        constexpr char kVendor[] = "Sporegram";
        std::array<std::uint8_t, 8 + 4 + sizeof(kVendor) - 1 + 4> tags{};
        std::memcpy(tags.data(), "OpusTags", 8);
        put_u32_le(tags.data() + 8,
                   static_cast<std::uint32_t>(sizeof(kVendor) - 1));
        std::memcpy(tags.data() + 12, kVendor, sizeof(kVendor) - 1);
        put_u32_le(tags.data() + 12 + sizeof(kVendor) - 1, 0);
        return queue_packet(tags.data(), tags.size(), 0, false) &&
               drain_pages(true);
    }

    // One packet is always held back: the granule of the final packet has to be
    // the stream's true length, and that is only known once recording stops.
    bool queue_encoded_frame(const std::uint8_t* bytes, std::size_t size,
                             std::uint64_t frame_count) {
        if (pending_size != 0 &&
            !queue_packet(pending_packet.data(), pending_size,
                          pending_granule, false)) {
            return false;
        }
        if (size > pending_packet.size()) return false;
        std::copy(bytes, bytes + size, pending_packet.begin());
        pending_size = size;
        pending_granule = static_cast<ogg_int64_t>(lookahead) +
                          static_cast<ogg_int64_t>(frame_count * 960U);
        return true;
    }

    // Everything the service has finished filling, folded to mono and pushed
    // into the queue the encoder reads. Buffers go straight back to the device:
    // one not re-appended is one the service can never fill again.
    void collect_buffers() {
        AudioInBuffer* released = nullptr;
        std::uint32_t count = 0;
        // 20 ms: long enough not to spin, short enough that Stop stays quick.
        if (R_FAILED(audinWaitCaptureFinish(&released, &count, 20'000'000ULL))) {
            return;
        }
        while (released != nullptr && count > 0) {
            absorb(*released);
            (void)audinAppendAudioInBuffer(released);
            released = nullptr;
            count = 0;
            if (R_FAILED(audinGetReleasedAudioInBuffer(&released, &count))) {
                return;
            }
        }
    }

    void absorb(const AudioInBuffer& buffer) {
        const auto* samples = static_cast<const std::int16_t*>(buffer.buffer);
        if (samples == nullptr || device_channels == 0) return;
        const std::size_t frames =
            static_cast<std::size_t>(buffer.data_size) /
            (sizeof(std::int16_t) * device_channels);
        if (frames == 0) return;

        // A queue this long means the encoder has fallen behind beyond any
        // hope of catching up — the console was suspended, most likely. Drop
        // the backlog rather than recording a minute of silence into it.
        if (pcm.size() > kMaximumQueuedSamples) {
            pcm.clear();
            resample_position = 0.0f;
        }

        const auto mono_at = [&](std::size_t frame) {
            std::int32_t sum = 0;
            for (std::uint32_t channel = 0; channel < device_channels;
                 ++channel) {
                sum += samples[frame * device_channels + channel];
            }
            return static_cast<std::int16_t>(sum /
                                             static_cast<std::int32_t>(
                                                 device_channels));
        };

        captured_samples.fetch_add(frames, std::memory_order_relaxed);
        if (device_rate == static_cast<std::uint32_t>(kEncodeRate)) {
            for (std::size_t frame = 0; frame < frames; ++frame) {
                pcm.push_back(mono_at(frame));
            }
            return;
        }
        // A device at some other rate: linear interpolation, the same shape
        // the 3DS path uses for its 16.36 kHz microphone.
        const float step = static_cast<float>(device_rate) /
                           static_cast<float>(kEncodeRate);
        float position = resample_position;
        while (position + 1.0f < static_cast<float>(frames)) {
            const auto first = static_cast<std::size_t>(position);
            const float fraction = position - static_cast<float>(first);
            const float a = static_cast<float>(mono_at(first));
            const float b = static_cast<float>(mono_at(first + 1));
            pcm.push_back(static_cast<std::int16_t>(a + (b - a) * fraction));
            position += step;
        }
        resample_position = position - static_cast<float>(frames);
        if (resample_position < 0.0f) resample_position = 0.0f;
    }

    CaptureResult capture_frame() {
        if (pcm.size() < static_cast<std::size_t>(kFrameSamples)) {
            return CaptureResult::NoData;
        }
        std::array<std::int16_t, kFrameSamples> frame{};
        for (int index = 0; index < kFrameSamples; ++index) {
            frame[static_cast<std::size_t>(index)] = pcm.front();
            pcm.pop_front();
        }

        // Two peaks per frame, as the 3DS path takes them: the waveform
        // Telegram shows is coarse, and a pair per 20 ms is already finer than
        // the 63 bytes it is packed into.
        std::uint16_t frame_peak = 0;
        for (int half = 0; half < 2; ++half) {
            std::uint16_t peak = 0;
            for (int index = half * (kFrameSamples / 2);
                 index < (half + 1) * (kFrameSamples / 2); ++index) {
                const int sample = frame[static_cast<std::size_t>(index)];
                const auto magnitude = static_cast<std::uint16_t>(
                    std::min(32767, sample < 0 ? -sample : sample));
                peak = std::max(peak, magnitude);
            }
            peaks.push_back(peak);
            frame_peak = std::max(frame_peak, peak);
        }
        level.store(static_cast<std::uint8_t>(
                        std::min<std::uint32_t>(
                            255U, static_cast<std::uint32_t>(frame_peak) *
                                      255U / 32767U)),
                    std::memory_order_relaxed);

        std::array<std::uint8_t, kMaximumPacketBytes> encoded{};
        const int size =
            opus_encode(encoder, frame.data(), kFrameSamples, encoded.data(),
                        static_cast<opus_int32>(encoded.size()));
        if (size <= 0) return CaptureResult::Error;
        const std::uint64_t frame_count =
            encoded_frames.fetch_add(1, std::memory_order_relaxed) + 1U;
        if (!queue_encoded_frame(encoded.data(),
                                 static_cast<std::size_t>(size), frame_count)) {
            return CaptureResult::Error;
        }
        return CaptureResult::Encoded;
    }

    bool finalize_recording(VoiceRecordingResult& result, std::string& error);
};

Recorder g_recorder;

bool Recorder::finalize_recording(VoiceRecordingResult& result,
                                  std::string& error) {
    result = {};
    error.clear();
    if (audin_started) {
        (void)audinStopAudioIn();
        audin_started = false;
    }

    // Whatever the service had already filled. Capped so that a suspended
    // console cannot make Stop take a visible amount of time.
    constexpr int kMaximumTailFrames = 32;
    for (int frame = 0; frame < kMaximumTailFrames; ++frame) {
        const CaptureResult captured = capture_frame();
        if (captured == CaptureResult::Error) {
            error = "Could not encode the recording";
            return false;
        }
        if (captured == CaptureResult::NoData) break;
    }

    const std::uint64_t frame_count =
        encoded_frames.load(std::memory_order_relaxed);
    if (frame_count * 20U < kMinimumDurationMs || pending_size == 0) {
        error = "Hold a little longer to record";
        return false;
    }

    const ogg_int64_t final_granule =
        static_cast<ogg_int64_t>(lookahead) +
        static_cast<ogg_int64_t>(frame_count * 960U);
    const int flush_frames = static_cast<int>(std::max<opus_int32>(
        1, (lookahead + kFrameSamples - 1) / kFrameSamples));
    std::array<std::int16_t, kFrameSamples> silence{};
    std::array<std::uint8_t, kMaximumPacketBytes> encoded{};
    for (int frame = 0; frame < flush_frames; ++frame) {
        const int size =
            opus_encode(encoder, silence.data(), kFrameSamples, encoded.data(),
                        static_cast<opus_int32>(encoded.size()));
        if (size <= 0 ||
            !queue_packet(pending_packet.data(), pending_size, pending_granule,
                          false)) {
            error = "Could not finish the recording";
            return false;
        }
        std::copy(encoded.begin(), encoded.begin() + size,
                  pending_packet.begin());
        pending_size = static_cast<std::size_t>(size);
        pending_granule = final_granule;
    }
    if (!queue_packet(pending_packet.data(), pending_size, final_granule,
                      true) ||
        !drain_pages(true)) {
        error = "Could not finish the recording";
        return false;
    }
    output.flush();
    if (!output) {
        error = "Could not save the recording";
        return false;
    }
    output.close();

    std::array<std::uint8_t, 16> md5_bytes{};
    if (mbedtls_md5_finish_ret(&md5, md5_bytes.data()) != 0) {
        error = "Could not finish the recording";
        return false;
    }
    mbedtls_md5_free(&md5);
    md5_initialized = false;
    digest.resize(md5_bytes.size() * 2U);
    for (std::size_t index = 0; index < md5_bytes.size(); ++index) {
        digest[index * 2U] = hex_digit(md5_bytes[index] >> 4U);
        digest[index * 2U + 1U] = hex_digit(md5_bytes[index] & 0x0fU);
    }
    if (std::rename(temporary_path.c_str(), final_path.c_str()) != 0) {
        error = "Could not finish saving the recording";
        return false;
    }

    const std::vector<std::uint8_t> normalized =
        app::voice_note::normalize_waveform(peaks);
    const std::vector<std::uint8_t> packed =
        app::voice_note::pack_waveform_5bit(normalized);
    if (packed.empty()) {
        error = "Could not finish the voice preview";
        return false;
    }
    result.path = final_path;
    result.md5_checksum = digest;
    result.waveform = packed;
    result.duration = static_cast<std::int32_t>(
        std::max<std::uint64_t>(1U, (frame_count + 49U) / 50U));
    result.size = file_bytes;
    return true;
}

void recorder_thread_entry() {
    while (!g_recorder.stop_requested.load(std::memory_order_acquire)) {
        g_recorder.collect_buffers();
        bool failed = false;
        for (int frame = 0; frame < kMaximumFramesPerPump; ++frame) {
            const CaptureResult captured = g_recorder.capture_frame();
            if (captured == CaptureResult::Error) {
                g_recorder.worker_error = "Could not encode the recording";
                failed = true;
                break;
            }
            if (captured == CaptureResult::NoData) break;
        }
        if (!g_recorder.output) {
            g_recorder.worker_error = "Could not save the recording";
            failed = true;
        }
        if (failed) break;
    }

    if (g_recorder.finish_requested.load(std::memory_order_acquire) &&
        g_recorder.worker_error.empty()) {
        std::string error;
        if (!g_recorder.finalize_recording(g_recorder.worker_result, error)) {
            g_recorder.worker_error =
                error.empty() ? "Could not finish the recording" : error;
        }
    }
    g_recorder.worker_done.store(true, std::memory_order_release);
}

bool fail_recording(const std::string& detail, std::string& error) {
    error = detail;
    g_recorder.reset(true);
    return false;
}

}  // namespace

bool start_voice_recorder(const std::string& path, std::string& error) {
    error.clear();
    g_recorder.reset(true);
    if (path.empty() || path.size() > 1000 ||
        path.rfind(kVoicePrefix, 0) != 0 ||
        path.find("..") != std::string::npos) {
        error = "Could not create a recording";
        return false;
    }
    if (mkdir(kVoiceFolder, 0777) != 0 && errno != EEXIST) {
        error = "Could not open the recordings folder";
        return false;
    }

    g_recorder.final_path = path;
    g_recorder.temporary_path = path + ".part";
    (void)std::remove(g_recorder.final_path.c_str());
    (void)std::remove(g_recorder.temporary_path.c_str());
    g_recorder.output.open(g_recorder.temporary_path,
                           std::ios::binary | std::ios::trunc);
    if (!g_recorder.output) {
        return fail_recording("Could not save the recording", error);
    }

    int opus_error = OPUS_OK;
    g_recorder.encoder =
        opus_encoder_create(kEncodeRate, 1, OPUS_APPLICATION_VOIP, &opus_error);
    if (opus_error != OPUS_OK || g_recorder.encoder == nullptr ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_COMPLEXITY(3)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_BITRATE(kBitrate)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_VBR(1)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_INBAND_FEC(0)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_DTX(0)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder,
                         OPUS_GET_LOOKAHEAD(&g_recorder.lookahead)) != OPUS_OK) {
        return fail_recording("Could not start voice recording", error);
    }

    const auto serial = static_cast<int>(
        (armGetSystemTick() ^ static_cast<std::uint64_t>(std::time(nullptr))) &
        0x7fffffffU);
    if (ogg_stream_init(&g_recorder.stream, serial == 0 ? 1 : serial) != 0) {
        return fail_recording("Could not start voice recording", error);
    }
    g_recorder.stream_initialized = true;
    mbedtls_md5_init(&g_recorder.md5);
    if (mbedtls_md5_starts_ret(&g_recorder.md5) != 0) {
        return fail_recording("Could not save the recording", error);
    }
    g_recorder.md5_initialized = true;
    if (!g_recorder.write_headers()) {
        return fail_recording("Could not save the recording", error);
    }

    // This console has no microphone of its own. Without a headset in the jack
    // or a USB microphone there is no input device at all, and saying so is
    // the whole of what can be done about it.
    if (R_FAILED(audinInitialize())) {
        return fail_recording(
            "No microphone. Plug a headset into the console", error);
    }
    g_recorder.audin_initialized = true;
    g_recorder.device_rate = audinGetSampleRate();
    g_recorder.device_channels = audinGetChannelCount();

    if (g_recorder.device_rate == 0 || g_recorder.device_channels == 0 ||
        g_recorder.device_channels > 8 ||
        audinGetPcmFormat() != PcmFormat_Int16) {
        return fail_recording("This microphone is not supported", error);
    }

    for (int index = 0; index < kCaptureBuffers; ++index) {
        void* memory = memalign(0x1000, kCaptureBufferBytes);
        if (memory == nullptr) {
            return fail_recording("Not enough memory to record", error);
        }
        std::memset(memory, 0, kCaptureBufferBytes);
        g_recorder.capture_memory[static_cast<std::size_t>(index)] = memory;
        AudioInBuffer& buffer =
            g_recorder.capture[static_cast<std::size_t>(index)];
        buffer.next = nullptr;
        buffer.buffer = memory;
        buffer.buffer_size = kCaptureBufferBytes;
        buffer.data_size = kCaptureBufferBytes;
        buffer.data_offset = 0;
    }

    if (R_FAILED(audinStartAudioIn())) {
        return fail_recording("The microphone could not be started", error);
    }
    g_recorder.audin_started = true;
    for (AudioInBuffer& buffer : g_recorder.capture) {
        if (R_FAILED(audinAppendAudioInBuffer(&buffer))) {
            return fail_recording("The microphone could not be started", error);
        }
    }

    g_recorder.active.store(true, std::memory_order_release);
    g_recorder.worker = std::thread(recorder_thread_entry);
    return true;
}

bool pump_voice_recorder(std::string& error) {
    error.clear();
    if (!g_recorder.active.load(std::memory_order_acquire) ||
        !g_recorder.worker_done.load(std::memory_order_acquire)) {
        return true;
    }
    const std::string detail = g_recorder.worker_error.empty()
                                   ? "Recording stopped unexpectedly"
                                   : g_recorder.worker_error;
    return fail_recording(detail, error);
}

bool finish_voice_recorder(VoiceRecordingResult& result, std::string& error) {
    result = {};
    error.clear();
    if (!g_recorder.active.load(std::memory_order_acquire)) {
        error = "No recording is active";
        return false;
    }
    g_recorder.finish_requested.store(true, std::memory_order_release);
    g_recorder.stop_requested.store(true, std::memory_order_release);
    g_recorder.join_worker();
    if (!g_recorder.worker_error.empty()) {
        return fail_recording(g_recorder.worker_error, error);
    }
    if (g_recorder.worker_result.path.empty()) {
        return fail_recording("Could not finish the recording", error);
    }
    result = std::move(g_recorder.worker_result);
    g_recorder.reset(false);
    return true;
}

void cancel_voice_recorder() { g_recorder.reset(true); }

void discard_voice_recording(const std::string& path) {
    if (path.rfind(kVoicePrefix, 0) != 0 ||
        path.find("..") != std::string::npos) {
        return;
    }
    (void)std::remove(path.c_str());
    (void)std::remove((path + ".part").c_str());
}

bool voice_recorder_is_active() {
    return g_recorder.active.load(std::memory_order_acquire);
}

std::uint64_t voice_recorder_elapsed_ms() {
    return g_recorder.encoded_frames.load(std::memory_order_relaxed) * 20U;
}

std::uint8_t voice_recorder_level() {
    return g_recorder.level.load(std::memory_order_relaxed);
}

std::uint64_t voice_recorder_samples() {
    return g_recorder.captured_samples.load(std::memory_order_relaxed);
}

}  // namespace tg3ds::ui
