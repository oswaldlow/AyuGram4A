#pragma once
// Offline native-only DSP/crypto budget check. Synthetic PCM, no MIC, socket,
// account or RPC. Uses the production worker's 128 KiB stack and priority.
#include <3ds.h>
#include <malloc.h>
#if __has_include(<opus/opus.h>)
#include <opus/opus.h>
#else
#include <opus.h>
#endif

#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

#include "call_echo_fixture.hpp"
#include "tg3ds/calls/audio.hpp"
#include "tg3ds/calls/echo.hpp"
#include "tg3ds/calls/wire.hpp"
#include "tg3ds/platform/network.hpp"
namespace tg3ds::ui {
namespace benchmark_detail {
// Voiced, amplitude-modulated harmonic signal with a little noise. SILK treats
// it as active speech, so pitch search and in-band FEC (LBRR) are exercised;
// the loopback tone above is not a worst case for the encoder.
inline void speech_like(std::int16_t* out, unsigned count, unsigned channels, unsigned rate,
                        std::uint64_t& position, std::uint32_t& random) {
    for (unsigned i = 0; i < count; ++i, ++position) {
        const double t = double(position) / rate;
        const double f0 = 140 + 20 * std::sin(t * 2 * 3.14159265 * 0.7);
        double v = 0;
        for (unsigned h = 1; h <= 8; ++h) v += std::sin(2 * 3.14159265 * f0 * h * t) / h;
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        v = v * 2500 * (0.6 + 0.4 * std::sin(t * 2 * 3.14159265 * 3)) +
            (int(random & 1023) - 512) * 0.5;
        const auto sample = static_cast<std::int16_t>(std::max(-32000.0, std::min(32000.0, v)));
        for (unsigned c = 0; c < channels; ++c) out[i * channels + c] = sample;
    }
}
// Mean encode microseconds per production 20 ms frame for one configuration.
inline std::uint64_t encode_cost(int complexity, int fec, unsigned frames) {
    using namespace calls;
    int error = 0;
    auto* encoder = opus_encoder_create(kCallSampleRate, 1, OPUS_APPLICATION_VOIP, &error);
    if (!encoder || error != OPUS_OK) return 0;
    bool ok = opus_encoder_ctl(encoder, OPUS_SET_BITRATE(20000)) == OPUS_OK;
    ok = ok && opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(complexity)) == OPUS_OK;
    ok = ok && opus_encoder_ctl(encoder, OPUS_SET_INBAND_FEC(fec)) == OPUS_OK;
    ok = ok && opus_encoder_ctl(encoder, OPUS_SET_PACKET_LOSS_PERC(fec ? 10 : 0)) == OPUS_OK;
    std::uint64_t total = 0, position = 0;
    std::uint32_t random = 0x2718281;
    AudioFrame frame{};
    std::array<unsigned char, 1275> out{};
    for (unsigned f = 0; ok && f < frames; ++f) {
        speech_like(frame.data(), frame.size(), 1, kCallSampleRate, position, random);
        const auto a = platform::monotonic_time_microseconds();
        const int n = opus_encode(encoder, frame.data(), kCallFrameSamples, out.data(), out.size());
        total += static_cast<std::uint64_t>(platform::monotonic_time_microseconds() - a);
        ok = n > 0;
    }
    opus_encoder_destroy(encoder);
    return ok && frames ? total / frames : 0;
}
// Mean microseconds to decode one 120 ms 48 kHz stereo 32 kbps packet, as an
// official peer may send, into the production 16 kHz mono decoder.
inline std::uint64_t decode_stereo_cost(unsigned packets) {
    using namespace calls;
    int error = 0;
    auto* encoder = opus_encoder_create(48000, 2, OPUS_APPLICATION_VOIP, &error);
    if (!encoder || error != OPUS_OK) return 0;
    auto* decoder = opus_decoder_create(kCallSampleRate, 1, &error);
    if (!decoder || error != OPUS_OK) {
        opus_encoder_destroy(encoder);
        return 0;
    }
    bool ok = opus_encoder_ctl(encoder, OPUS_SET_BITRATE(32000)) == OPUS_OK;
    std::vector<std::int16_t> pcm(5760 * 2), decoded(1920);
    std::array<unsigned char, 1275> packet{};
    std::uint64_t total = 0, position = 0;
    std::uint32_t random = 0x1414213;
    for (unsigned p = 0; ok && p < packets; ++p) {
        speech_like(pcm.data(), 5760, 2, 48000, position, random);
        const int size = opus_encode(encoder, pcm.data(), 5760, packet.data(), packet.size());
        ok = size > 0;
        if (!ok) break;
        const auto a = platform::monotonic_time_microseconds();
        const int count = opus_decode(decoder, packet.data(), size, decoded.data(), 1920, 0);
        total += static_cast<std::uint64_t>(platform::monotonic_time_microseconds() - a);
        ok = count == 1920;
    }
    opus_encoder_destroy(encoder);
    opus_decoder_destroy(decoder);
    return ok && packets ? total / packets : 0;
}
}  // namespace benchmark_detail
inline void native_call_benchmark() {
    struct Result {
        bool passed = false;
        unsigned frames = 0;
        unsigned echo_millidb = 0, near_milli = 0;
        std::uint64_t total = 0, maximum = 0, echo = 0, codec = 0, encode = 0, decode = 0,
                      crypto = 0;
        std::uint32_t allocated = 0, residual = 0;
        // Informational budget matrix on one signal: shorter AEC tails,
        // encoder complexity/FEC alternatives, official-style stereo decode.
        std::array<std::uint64_t, 3> aec_us{};
        std::array<unsigned, 3> aec_millidb{}, aec_near{};
        std::array<std::uint64_t, 4> encode_variants{};
        std::uint64_t decode_stereo_us = 0;
    } result;
    const auto run = [](void* context) {
        auto& out = *static_cast<Result*>(context);
        using namespace calls;
        const auto before = mallinfo().uordblks;
        {
            CallAudio audio(true);
            EchoCanceller echo;
            Key key{};
            for (unsigned i = 0; i < key.size(); ++i) key[i] = i;
            WireConnection send(key, true, false), receive(key, false, false);
            if (!audio.ready() || !echo.open()) return;
            AudioFrame far{}, mic{}, heard{};
            for (unsigned i = 0; i < far.size(); ++i)
                far[i] = static_cast<std::int16_t>(5000 * std::sin(i * 0.132));
            Bytes rtp, packet;
            std::vector<WireMessage> decoded;
            for (unsigned frame = 0; frame < 400; ++frame) {
                mic = far;
                const auto a = platform::monotonic_time_microseconds();
                echo.playback(far, frame * 20000);
                echo.capture(mic, frame * 20000);
                const auto b = platform::monotonic_time_microseconds();
                if (!audio.encode(mic, false, rtp)) return;
                // Loop back as the remote SSRC; no microphone or network.
                rtp[11] = 1;
                const auto c = platform::monotonic_time_microseconds();
                const auto now = std::uint64_t(1000 + frame * 20);
                if (!send.send(audio_message(std::move(rtp)), now, packet) ||
                    !receive.receive(packet, decoded) || decoded.size() != 1)
                    return;
                const auto d = platform::monotonic_time_microseconds();
                if (!audio.receive(decoded[0].body, now)) return;
                audio.play(now, heard);
                const auto e = platform::monotonic_time_microseconds();
                out.total += e - a;
                out.maximum = std::max(out.maximum, std::uint64_t(e - a));
                out.echo += b - a;
                out.codec += c - b + e - d;
                out.encode += c - b;
                out.decode += e - d;
                out.crypto += d - c;
                out.allocated =
                    std::max(out.allocated,
                             static_cast<std::uint32_t>(
                                 mallinfo().uordblks > before ? mallinfo().uordblks - before : 0));
                ++out.frames;
            }
            out.passed = audio.stats().received == 400 && audio.stats().invalid == 0;
        }
        const auto quality = test::echo_quality();
        out.passed = out.passed && quality.passed();
        out.echo_millidb = static_cast<unsigned>(std::max(0.0, quality.attenuation_db) * 1000);
        out.near_milli = static_cast<unsigned>(quality.double_talk_energy * 1000);
        out.residual = static_cast<std::uint32_t>(
            mallinfo().uordblks > before ? mallinfo().uordblks - before : 0);
        const std::array<unsigned, 3> tails{kEchoFilterLength, 3072, 2048};
        for (unsigned i = 0; i < tails.size(); ++i) {
            const auto q = i == 0 ? quality : test::echo_quality(tails[i]);
            out.aec_us[i] = q.capture_us;
            out.aec_millidb[i] = static_cast<unsigned>(std::max(0.0, q.attenuation_db) * 1000);
            out.aec_near[i] = static_cast<unsigned>(q.double_talk_energy * 1000);
        }
        out.encode_variants = {
            benchmark_detail::encode_cost(3, 1, 400), benchmark_detail::encode_cost(3, 0, 400),
            benchmark_detail::encode_cost(1, 1, 400), benchmark_detail::encode_cost(1, 0, 400)};
        out.decode_stereo_us = benchmark_detail::decode_stereo_cost(8);
    };
    Thread thread = threadCreate(run, &result, 128 * 1024, 0x30, -2, false);
    if (thread) {
        threadJoin(thread, U64_MAX);
        threadFree(thread);
    }
    FILE* file = std::fopen("sdmc:/3ds/telegram-3ds/qa-call-performance.tsv", "w");
    if (file) {
        std::fprintf(file,
                     "pass\tframes\tmean_us\tmax_us\techo_mean_us\tcodec_mean_us\tcrypto_mean_"
                     "us\tencode_mean_us\tdecode_mean_us\theap_peak_delta\theap_residual\tworker_"
                     "stack\techo_millidb\tnear_milli\taec4096_us\taec3072_us\taec3072_millidb\t"
                     "aec3072_near\taec2048_us\taec2048_millidb\taec2048_near\tenc_c3_fec_us\t"
                     "enc_c3_us\tenc_c1_fec_us\tenc_c1_us\tdec_stereo120_us\topus\n");
        const auto n = std::max(1u, result.frames);
        std::fprintf(
            file,
            "%u\t%u\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%lu\t%lu\t131072\t%u\t%u\t%llu\t%"
            "llu\t%u\t%u\t%llu\t%u\t%u\t%llu\t%llu\t%llu\t%llu\t%llu\t%s\n",
            result.passed, result.frames, result.total / n, result.maximum, result.echo / n,
            result.codec / n, result.crypto / n, result.encode / n, result.decode / n,
            static_cast<unsigned long>(result.allocated),
            static_cast<unsigned long>(result.residual), result.echo_millidb, result.near_milli,
            result.aec_us[0], result.aec_us[1], result.aec_millidb[1], result.aec_near[1],
            result.aec_us[2], result.aec_millidb[2], result.aec_near[2], result.encode_variants[0],
            result.encode_variants[1], result.encode_variants[2], result.encode_variants[3],
            result.decode_stereo_us, opus_get_version_string());
        std::fclose(file);
    }
}
}  // namespace tg3ds::ui
