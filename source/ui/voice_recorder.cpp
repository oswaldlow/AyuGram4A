#include "tg3ds/ui/voice_recorder.hpp"

#include <3ds.h>
#include <mbedtls/md5.h>
#include <ogg/ogg.h>
#include <opus/opus.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <malloc.h>
#include <string>
#include <sys/stat.h>
#include <utility>
#include <vector>

#include "tg3ds/app/voice_note.hpp"

namespace tg3ds::ui {
namespace {

constexpr std::uint32_t kMicBufferSize = 0x10000;
constexpr int kEncodeRate = 16000;
constexpr int kFrameSamples = kEncodeRate / 50;
constexpr float kMicRate = 16364.479f;
constexpr int kBitrate = 24000;
constexpr std::uint64_t kMinimumDurationMs = 1000;
constexpr int kMaximumFramesPerPump = 4;
constexpr std::size_t kMaximumPacketBytes = 1500;
constexpr std::size_t kRecorderStackSize = 64 * 1024;
constexpr std::int64_t kRecorderIdleSleepNs = 2 * 1000 * 1000;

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
    Thread worker = nullptr;
    std::string worker_error;
    VoiceRecordingResult worker_result;
    bool mic_initialized = false;
    bool mic_sampling = false;
    bool stream_initialized = false;
    bool md5_initialized = false;
    std::uint8_t* mic_buffer = nullptr;
    std::uint32_t mic_data_size = 0;
    std::uint32_t read_offset = 0;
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
        if (worker == nullptr) return;
        (void)threadJoin(worker, U64_MAX);
        threadFree(worker);
        worker = nullptr;
    }

    void stop_worker() {
        if (worker == nullptr) return;
        stop_requested.store(true, std::memory_order_release);
        join_worker();
    }

    void release_hardware() {
        if (mic_initialized) {
            if (mic_sampling) {
                (void)MICU_StopSampling();
                mic_sampling = false;
            }
            (void)MICU_SetPower(false);
            micExit();
            mic_initialized = false;
        }
        if (encoder != nullptr) {
            opus_encoder_destroy(encoder);
            encoder = nullptr;
        }
        if (mic_buffer != nullptr) {
            free(mic_buffer);
            mic_buffer = nullptr;
        }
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
            if (!temporary_path.empty())
                (void)std::remove(temporary_path.c_str());
            if (!final_path.empty()) (void)std::remove(final_path.c_str());
        }
        active.store(false, std::memory_order_release);
        stop_requested.store(false, std::memory_order_relaxed);
        finish_requested.store(false, std::memory_order_relaxed);
        worker_done.store(false, std::memory_order_relaxed);
        worker_error.clear();
        worker_result = {};
        mic_data_size = 0;
        read_offset = 0;
        resample_position = 0.0f;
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
        head[8] = 1;
        head[9] = 1;
        const std::uint16_t pre_skip = static_cast<std::uint16_t>(
            std::min<opus_int32>(65535, std::max<opus_int32>(0, lookahead * 3)));
        put_u16_le(head.data() + 10, pre_skip);
        put_u32_le(head.data() + 12, kEncodeRate);
        put_u16_le(head.data() + 16, 0);
        head[18] = 0;
        if (!queue_packet(head.data(), head.size(), 0, false) ||
            !drain_pages(true)) {
            return false;
        }

        constexpr char kVendor[] = "AAhead";
        std::array<std::uint8_t, 8 + 4 + sizeof(kVendor) - 1 + 4> tags{};
        std::memcpy(tags.data(), "OpusTags", 8);
        put_u32_le(tags.data() + 8,
                   static_cast<std::uint32_t>(sizeof(kVendor) - 1));
        std::memcpy(tags.data() + 12, kVendor, sizeof(kVendor) - 1);
        put_u32_le(tags.data() + 12 + sizeof(kVendor) - 1, 0);
        return queue_packet(tags.data(), tags.size(), 0, false) &&
               drain_pages(true);
    }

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
        pending_granule = static_cast<ogg_int64_t>(lookahead * 3) +
                          static_cast<ogg_int64_t>(frame_count * 960U);
        return true;
    }

    CaptureResult capture_frame() {
        const std::uint32_t sample_bytes = 2;
        const std::uint32_t write_offset = micGetLastSampleOffset();
        std::uint32_t available = write_offset >= read_offset
                                      ? write_offset - read_offset
                                      : mic_data_size - read_offset + write_offset;
        available /= sample_bytes;
        const std::uint32_t needed = static_cast<std::uint32_t>(
            kFrameSamples * (kMicRate / static_cast<float>(kEncodeRate))) + 2U;
        if (available < needed) return CaptureResult::NoData;
        if (available > (mic_data_size / sample_bytes) / 2U) {
            read_offset = write_offset;
            resample_position = 0.0f;
            return CaptureResult::NoData;
        }

        std::array<std::int16_t, kFrameSamples> pcm{};
        const float step = kMicRate / static_cast<float>(kEncodeRate);
        float position = resample_position;
        const std::uint32_t total_samples = mic_data_size / sample_bytes;
        for (int index = 0; index < kFrameSamples; ++index) {
            const std::uint32_t source = static_cast<std::uint32_t>(position);
            const float fraction = position - static_cast<float>(source);
            const std::uint32_t first =
                (read_offset / sample_bytes + source) % total_samples;
            const std::uint32_t second = (first + 1U) % total_samples;
            std::int16_t a = 0;
            std::int16_t b = 0;
            std::memcpy(&a, mic_buffer + first * sample_bytes, sample_bytes);
            std::memcpy(&b, mic_buffer + second * sample_bytes, sample_bytes);
            pcm[static_cast<std::size_t>(index)] = static_cast<std::int16_t>(
                static_cast<float>(a) +
                (static_cast<float>(b) - static_cast<float>(a)) * fraction);
            position += step;
        }
        const std::uint32_t consumed = static_cast<std::uint32_t>(position);
        resample_position = position - static_cast<float>(consumed);
        read_offset = (read_offset + consumed * sample_bytes) % mic_data_size;

        std::uint16_t frame_peak = 0;
        for (int half = 0; half < 2; ++half) {
            std::uint16_t peak = 0;
            for (int index = half * (kFrameSamples / 2);
                 index < (half + 1) * (kFrameSamples / 2); ++index) {
                const int sample = pcm[static_cast<std::size_t>(index)];
                const std::uint16_t magnitude = static_cast<std::uint16_t>(
                    std::min(32767, sample < 0 ? -sample : sample));
                peak = std::max(peak, magnitude);
            }
            peaks.push_back(peak);
            frame_peak = std::max(frame_peak, peak);
        }
        level.store(static_cast<std::uint8_t>(
            std::min<std::uint32_t>(255U,
                static_cast<std::uint32_t>(frame_peak) * 255U / 32767U)),
            std::memory_order_relaxed);

        std::array<std::uint8_t, kMaximumPacketBytes> encoded{};
        const int size = opus_encode(
            encoder, pcm.data(), kFrameSamples, encoded.data(),
            static_cast<opus_int32>(encoded.size()));
        if (size <= 0) return CaptureResult::Error;
        const std::uint64_t frame_count =
            encoded_frames.fetch_add(1, std::memory_order_relaxed) + 1U;
        if (!queue_encoded_frame(encoded.data(), static_cast<std::size_t>(size),
                                 frame_count)) {
            return CaptureResult::Error;
        }
        return CaptureResult::Encoded;
    }

    bool finalize_recording(VoiceRecordingResult& result, std::string& error);
};

Recorder g_recorder;

void recorder_thread_entry(void*);

bool Recorder::finalize_recording(VoiceRecordingResult& result,
                                  std::string& error) {
    result = {};
    error.clear();
    if (mic_sampling) {
        (void)MICU_StopSampling();
        mic_sampling = false;
    }

    // Consume the small tail already present in the circular MIC buffer. The
    // live worker normally stays caught up, so cap this to keep Stop snappy if
    // the system was suspended or heavily stalled.
    constexpr int kMaximumTailFrames = 16;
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
        static_cast<ogg_int64_t>(lookahead * 3) +
        static_cast<ogg_int64_t>(frame_count * 960U);
    const int flush_frames = static_cast<int>(std::max<opus_int32>(
        1, (lookahead + kFrameSamples - 1) / kFrameSamples));
    std::array<std::int16_t, kFrameSamples> silence{};
    std::array<std::uint8_t, kMaximumPacketBytes> encoded{};
    for (int frame = 0; frame < flush_frames; ++frame) {
        const int size = opus_encode(
            encoder, silence.data(), kFrameSamples, encoded.data(),
            static_cast<opus_int32>(encoded.size()));
        if (size <= 0 ||
            !queue_packet(pending_packet.data(), pending_size,
                          pending_granule, false)) {
            error = "Could not finish the recording";
            return false;
        }
        std::copy(encoded.begin(), encoded.begin() + size,
                  pending_packet.begin());
        pending_size = static_cast<std::size_t>(size);
        pending_granule = final_granule;
    }
    if (!queue_packet(pending_packet.data(), pending_size, final_granule, true) ||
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

void recorder_thread_entry(void*) {
    while (!g_recorder.stop_requested.load(std::memory_order_acquire)) {
        bool progressed = false;
        bool failed = false;
        for (int frame = 0; frame < kMaximumFramesPerPump; ++frame) {
            const CaptureResult captured = g_recorder.capture_frame();
            if (captured == CaptureResult::Error) {
                g_recorder.worker_error = "Could not encode the recording";
                failed = true;
                break;
            }
            if (captured == CaptureResult::NoData) break;
            progressed = true;
        }
        if (!g_recorder.output) {
            g_recorder.worker_error = "Could not save the recording";
            failed = true;
        }
        if (failed) break;
        if (!progressed) svcSleepThread(kRecorderIdleSleepNs);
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
        path.rfind("sdmc:/3ds/telegram-3ds/voice/", 0) != 0 ||
        path.find("..") != std::string::npos) {
        error = "Could not create a recording";
        return false;
    }
    if (mkdir("sdmc:/3ds/telegram-3ds/voice", 0777) != 0 &&
        errno != EEXIST) {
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
    g_recorder.encoder = opus_encoder_create(
        kEncodeRate, 1, OPUS_APPLICATION_VOIP, &opus_error);
    if (opus_error != OPUS_OK || g_recorder.encoder == nullptr ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_COMPLEXITY(0)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_BITRATE(kBitrate)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_VBR(1)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_INBAND_FEC(0)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder, OPUS_SET_DTX(0)) != OPUS_OK ||
        opus_encoder_ctl(g_recorder.encoder,
                         OPUS_GET_LOOKAHEAD(&g_recorder.lookahead)) != OPUS_OK) {
        return fail_recording("Could not start voice recording", error);
    }

    const int serial = static_cast<int>(
        (osGetTime() ^ static_cast<std::uint64_t>(svcGetSystemTick())) &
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

    g_recorder.mic_buffer = static_cast<std::uint8_t*>(
        memalign(0x1000, kMicBufferSize));
    if (g_recorder.mic_buffer == nullptr) {
        return fail_recording("Not enough memory to record", error);
    }
    std::memset(g_recorder.mic_buffer, 0, kMicBufferSize);
    if (R_FAILED(micInit(g_recorder.mic_buffer, kMicBufferSize))) {
        return fail_recording("The microphone is unavailable", error);
    }
    g_recorder.mic_initialized = true;
    g_recorder.mic_data_size = micGetSampleDataSize();
    if (g_recorder.mic_data_size < 4096 ||
        R_FAILED(MICU_SetPower(true)) || R_FAILED(MICU_SetGain(60)) ||
        R_FAILED(MICU_SetClamp(false)) ||
        R_FAILED(MICU_StartSampling(MICU_ENCODING_PCM16_SIGNED,
                                    MICU_SAMPLE_RATE_16360, 0,
                                    g_recorder.mic_data_size, true))) {
        return fail_recording("The microphone is unavailable", error);
    }
    g_recorder.mic_sampling = true;
    g_recorder.read_offset = micGetLastSampleOffset();
    g_recorder.active.store(true, std::memory_order_release);
    g_recorder.worker = threadCreate(recorder_thread_entry, nullptr,
                                     kRecorderStackSize, 0x3F, 0, false);
    if (g_recorder.worker == nullptr) {
        g_recorder.active.store(false, std::memory_order_release);
        return fail_recording("Not enough memory to record", error);
    }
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
    if (path.rfind("sdmc:/3ds/telegram-3ds/voice/", 0) != 0 ||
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

}  // namespace tg3ds::ui
