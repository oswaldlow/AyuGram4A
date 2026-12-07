#include "tg3ds/ui/audio_decoder.hpp"
#include "tg3ds/ui/media_format.hpp"
#include <opus/opusfile.h>
#include <mpg123.h>
#include <tremor/ivorbisfile.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <climits>
#include <cstring>
#include <limits>
#include <new>

namespace tg3ds::ui {
namespace {
std::uint16_t le16(const unsigned char* b) { return b[0] | (b[1] << 8); }
std::uint32_t le32(const unsigned char* b) { return le16(b) | (static_cast<std::uint32_t>(le16(b + 2)) << 16); }
bool valid_rate(long rate) { return rate >= 8000 && rate <= 48000; }
int opus_read(void* file, unsigned char* data, int bytes) {
    const std::size_t got = std::fread(data, 1, static_cast<std::size_t>(bytes), static_cast<FILE*>(file));
    return got == 0 && std::ferror(static_cast<FILE*>(file)) ? -1 : static_cast<int>(got);
}
int file_close(void* file) { return std::fclose(static_cast<FILE*>(file)); }
std::size_t vorbis_read(void* ptr, std::size_t size, std::size_t count, void* file) {
    return std::fread(ptr, size, count, static_cast<FILE*>(file));
}
}  // namespace

struct AudioDecoder::State {
    MediaFormat format = MediaFormat::Unknown;
    OggOpusFile* opus = nullptr;
    OggVorbis_File vorbis{};
    bool vorbis_open = false;
    mpg123_handle* mp3 = nullptr;
    FILE* file = nullptr;
    int rate = 48000;
    int channels = 2;
    int bits = 16;
    std::int64_t file_bytes = 0;
    std::uint32_t wav_remaining = 0;
    std::uint32_t wav_total = 0;
    std::array<unsigned char, 19200> scratch{};
    ~State() {
        if (opus) { op_free(opus); file = nullptr; }
        if (vorbis_open) { ov_clear(&vorbis); file = nullptr; }
        if (mp3) { mpg123_close(mp3); mpg123_delete(mp3); }
        if (file) std::fclose(file);
    }
    bool open_wav(std::string& error) {
        std::array<unsigned char, 16> head{};
        if (std::fread(head.data(), 1, 12, file) != 12) return false;
        bool have_format = false;
        // RIFF chunk lengths are bounded against the actual file before seek.
        for (int chunks = 0; chunks < 256; ++chunks) {
            if (std::fread(head.data(), 1, 8, file) != 8) break;
            const std::uint32_t size = le32(head.data() + 4);
            const long offset = std::ftell(file);
            if (offset < 0 || size > static_cast<std::uint64_t>(file_bytes - offset)) break;
            if (std::memcmp(head.data(), "fmt ", 4) == 0) {
                if (size < 16 || std::fread(head.data(), 1, 16, file) != 16) break;
                channels = le16(head.data() + 2); rate = static_cast<int>(le32(head.data() + 4)); bits = le16(head.data() + 14);
                if (le16(head.data()) != 1 || (channels != 1 && channels != 2) ||
                    (bits != 8 && bits != 16) || !valid_rate(rate) ||
                    le16(head.data() + 12) != channels * bits / 8) {
                    error = "WAV needs PCM 8/16-bit, mono/stereo, 8-48 kHz";
                    return false;
                }
                have_format = true;
            } else if (std::memcmp(head.data(), "data", 4) == 0 && have_format) {
                wav_remaining = wav_total = size - size % (channels * bits / 8);
                return wav_remaining > 0;
            }
            const std::uint64_t next = static_cast<std::uint64_t>(offset) + size + (size & 1U);
            if (next > static_cast<std::uint64_t>(file_bytes) || next > LONG_MAX ||
                std::fseek(file, static_cast<long>(next), SEEK_SET) != 0) break;
        }
        error = "WAV data is missing or damaged";
        return false;
    }
};

AudioDecoder::AudioDecoder() = default;
AudioDecoder::~AudioDecoder() { close(); }
void AudioDecoder::close() { delete state_; state_ = nullptr; }
bool AudioDecoder::open(const std::string& path, std::string& error) {
    close(); error.clear();
    const MediaFileInfo info = inspect_media_file(path);
    if (!info.available) { error = "Audio file is missing or empty"; return false; }
    if (!media_format_is_audio(info.format)) { error = "Audio format is not supported"; return false; }
    // libctru/newlib file offsets are signed 32 bit.
    if (info.bytes > 1024LL * 1024 * 1024) { error = "Audio exceeds the 1 GB playback limit"; return false; }
    state_ = new (std::nothrow) State();
    if (!state_) { error = "Not enough memory for audio"; return false; }
    State& s = *state_;
    s.format = info.format; s.file_bytes = info.bytes;
    bool ok = false;
    if (s.format == MediaFormat::Mp3) {
        static const bool initialized = mpg123_init() == MPG123_OK;
        int code = 0;
        if (initialized) s.mp3 = mpg123_new(nullptr, &code);
        if (s.mp3) {
            mpg123_param(s.mp3, MPG123_ADD_FLAGS, MPG123_FORCE_STEREO | MPG123_SKIP_ID3V2 | MPG123_QUIET, 0);
            mpg123_format_none(s.mp3);
            const long* rates = nullptr; std::size_t count = 0; mpg123_rates(&rates, &count);
            for (std::size_t i = 0; i < count; ++i) if (valid_rate(rates[i]))
                mpg123_format(s.mp3, rates[i], MPG123_STEREO, MPG123_ENC_SIGNED_16);
            long rate = 0; int encoding = 0;
            ok = mpg123_open(s.mp3, path.c_str()) == MPG123_OK &&
                 mpg123_getformat(s.mp3, &rate, &s.channels, &encoding) == MPG123_OK &&
                 valid_rate(rate) && s.channels == 2 && encoding == MPG123_ENC_SIGNED_16;
            s.rate = static_cast<int>(rate);
        }
        if (!ok) error = "MP3 could not be decoded";
    } else {
        s.file = std::fopen(path.c_str(), "rb");
        if (s.file && s.format == MediaFormat::Opus) {
            const OpusFileCallbacks callbacks{opus_read, nullptr, nullptr, file_close};
            int code = 0;
            // Nonseekable callbacks avoid scanning/indexing every chained link.
            s.opus = op_open_callbacks(s.file, &callbacks, nullptr, 0, &code);
            ok = s.opus != nullptr;
            if (!ok) error = "Voice message could not be decoded";
        } else if (s.file && s.format == MediaFormat::Vorbis) {
            const ov_callbacks callbacks{vorbis_read, nullptr, file_close, nullptr};
            s.vorbis_open = ov_open_callbacks(s.file, &s.vorbis, nullptr, 0, callbacks) == 0;
            if (s.vorbis_open) {
                const vorbis_info* vi = ov_info(&s.vorbis, -1);
                ok = vi && valid_rate(vi->rate) && (vi->channels == 1 || vi->channels == 2);
                if (ok) { s.rate = vi->rate; s.channels = vi->channels; }
            }
            if (!ok) error = "Vorbis needs mono/stereo audio at 8-48 kHz";
        } else if (s.file && s.format == MediaFormat::Wav) {
            ok = s.open_wav(error);
        }
    }
    if (!ok) {
        if (error.empty()) error = "Audio file could not be opened";
        close();
    }
    return ok;
}

int AudioDecoder::read_stereo(std::int16_t* out, int capacity, std::string& error) {
    if (!state_ || !out || capacity <= 0) return 0;
    State& s = *state_;
    capacity = std::min(capacity, 4800);
    if (s.opus) {
        // A damaged page may be skipped, but repeated holes cannot stall UI.
        for (int attempt = 0; attempt < 4; ++attempt) {
            const int got = op_read_stereo(s.opus, out, capacity * 2);
            if (got >= 0) return got;
            if (got != OP_HOLE) break;
        }
        error = "Voice message could not be decoded";
        return -1;
    }
    if (s.mp3) {
        for (int attempt = 0; attempt < 3; ++attempt) {
            std::size_t bytes = 0;
            const int result = mpg123_read(s.mp3, reinterpret_cast<unsigned char*>(out), capacity * 4U, &bytes);
            if (result == MPG123_NEW_FORMAT) {
                long rate = 0; int channels = 0, encoding = 0;
                if (mpg123_getformat(s.mp3, &rate, &channels, &encoding) != MPG123_OK ||
                    rate != s.rate || channels != 2 || encoding != MPG123_ENC_SIGNED_16) {
                    error = "MP3 changes audio format mid-file"; return -1;
                }
                continue;
            }
            if (result == MPG123_OK || result == MPG123_DONE) return static_cast<int>(bytes / 4);
            break;
        }
        error = "MP3 data is damaged"; return -1;
    }
    int frames = 0;
    if (s.vorbis_open) {
        long bytes = 0; int link = 0;
        for (int attempt = 0; attempt < 4; ++attempt) {
            bytes = ov_read(&s.vorbis, reinterpret_cast<char*>(s.scratch.data()), capacity * s.channels * 2, &link);
            if (bytes != OV_HOLE) break;
        }
        const vorbis_info* vi = ov_info(&s.vorbis, -1);
        if (bytes < 0 || !vi || vi->rate != s.rate || vi->channels != s.channels) {
            error = "Vorbis data is damaged or changes audio format"; return -1;
        }
        frames = static_cast<int>(bytes / (s.channels * 2));
    } else {
        const int stride = s.channels * s.bits / 8;
        const std::size_t wanted = std::min<std::uint32_t>(s.wav_remaining, capacity * stride);
        const std::size_t got = std::fread(s.scratch.data(), 1, wanted, s.file);
        if (got != wanted) { error = "WAV data is truncated"; return -1; }
        s.wav_remaining -= got;
        frames = static_cast<int>(got / stride);
    }
    const auto sample = [&s](int index) -> std::int16_t {
        if (s.bits == 8) return static_cast<std::int16_t>((static_cast<int>(s.scratch[index]) - 128) * 256);
        return static_cast<std::int16_t>(le16(s.scratch.data() + index * 2));
    };
    for (int frame = 0; frame < frames; ++frame) {
        out[frame * 2] = sample(frame * s.channels);
        out[frame * 2 + 1] = sample(frame * s.channels + (s.channels == 2 ? 1 : 0));
    }
    return frames;
}
int AudioDecoder::sample_rate() const { return state_ ? state_->rate : 48000; }
float AudioDecoder::progress() const {
    if (!state_) return 0;
    const State& s = *state_;
    if (s.format == MediaFormat::Wav && s.wav_total)
        return static_cast<float>(s.wav_total - s.wav_remaining) / s.wav_total;
    const auto position = s.mp3 ? mpg123_tell_stream(s.mp3) : (s.file ? std::ftell(s.file) : 0);
    return s.file_bytes > 0 ? std::clamp(static_cast<float>(position) / s.file_bytes, 0.0f, 1.0f) : 0;
}
}  // namespace tg3ds::ui
