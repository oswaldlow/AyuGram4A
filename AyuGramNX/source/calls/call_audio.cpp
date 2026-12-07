#if __has_include(<opus/opus.h>)
#include <opus/opus.h>
#else
#include <opus.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>

#include "tg3ds/calls/audio.hpp"
#include "tg3ds/calls/rtcp.hpp"
#include "tg3ds/platform/slow_trace.hpp"

namespace tg3ds::calls {
namespace {
std::uint32_t number(const std::uint8_t* p, unsigned n) {
    std::uint32_t x = 0;
    while (n--) x = (x << 8) | *p++;
    return x;
}
void be(Bytes& b, std::uint32_t n, unsigned count) {
    for (unsigned i = count; i; --i) b.push_back(static_cast<std::uint8_t>(n >> ((i - 1) * 8)));
}
int sequence_difference(std::uint16_t a, std::uint16_t b) {
    const auto d = static_cast<std::uint16_t>(a - b);
    return d >= 32768 ? int(d) - 65536 : int(d);
}
}  // namespace
struct CallAudio::Impl {
    struct Packet {
        std::uint16_t seq = 0;
        std::uint32_t timestamp = 0;
        Bytes opus;
        unsigned samples = 0;
    };
    OpusEncoder* encoder = nullptr;
    OpusDecoder* decoder = nullptr;
    std::uint32_t outgoing_ssrc = 0, incoming_ssrc = 0, timestamp = 0;
    std::uint16_t outgoing_seq = 0, expected_seq = 0;
    bool started = false, have_first = false;
    std::uint64_t start_at = 0, last_receive = 0;
    int last_samples = 320;
    std::deque<Packet> packets;
    std::array<std::int16_t, 1920> decoded{};
    std::size_t decoded_at = 0, decoded_count = 0;
    AudioStats stats;
    std::int16_t previous_sample = 0;
    bool fade_next = false;
    unsigned buffered_samples() const {
        unsigned total = static_cast<unsigned>(decoded_count - decoded_at);
        auto seq = expected_seq;
        auto missing_samples = last_samples;
        for (const auto& packet : packets) {
            total += std::max(0, sequence_difference(packet.seq, seq)) * missing_samples;
            total += packet.samples;
            seq = static_cast<std::uint16_t>(packet.seq + 1);
            missing_samples = packet.samples;
        }
        return total;
    }
    void limit_delay(std::uint64_t now) {
        // One long packet plus the 60 ms jitter cushion and one 20 ms DAC
        // quantum is normal occupancy, not a scheduler backlog. In particular,
        // 80 ms of decoded tail + a fresh 120 ms packet must not skip the tail
        // and move playout ahead of the remote sample clock.
        unsigned largest_packet = static_cast<unsigned>(last_samples);
        for (const auto& packet : packets)
            largest_packet = std::max(largest_packet, packet.samples);
        const auto limit = std::max<unsigned>(kCallSampleRate * 180 / 1000,
                                              largest_packet + kCallSampleRate * 80 / 1000);
        // Count actual Opus duration: 32 packets can be up to 3.84 seconds.
        if (buffered_samples() > limit) {
            ++stats.trim_events;
            decoded_at = decoded_count = 0;
            // Skip missing sequence slots as well as queued old speech.
            if (!packets.empty()) expected_seq = packets.front().seq;
            while (packets.size() > 1 && buffered_samples() > kCallSampleRate * 80 / 1000) {
                packets.pop_front();
                ++stats.trimmed_packets;
                expected_seq = packets.front().seq;
            }
            if (!packets.empty()) expected_seq = packets.front().seq;
            // A real catch-up must retain a jitter cushion. Otherwise the next
            // ordinary packet arrives just after PLC has retired its sequence.
            // Keep started: retired packets cannot move expected_seq backwards
            // while an already-playing stream is rebuffering.
            start_at = now + 60;
            opus_decoder_ctl(decoder, OPUS_RESET_STATE);
            fade_next = true;
        }
        stats.max_queued_ms = std::max<std::uint32_t>(stats.max_queued_ms,
                                                      buffered_samples() * 1000 / kCallSampleRate);
    }
    CallRtcp rtcp;
    explicit Impl(bool caller)
        : outgoing_ssrc(caller ? 2 : 1), incoming_ssrc(caller ? 1 : 2), rtcp(caller) {
        int error = 0;
        encoder = opus_encoder_create(kCallSampleRate, 1, OPUS_APPLICATION_VOIP, &error);
        if (error != OPUS_OK) encoder = nullptr;
        decoder = opus_decoder_create(kCallSampleRate, 1, &error);
        if (error != OPUS_OK) decoder = nullptr;
        if (encoder) {
            bool ok = opus_encoder_ctl(encoder, OPUS_SET_BITRATE(20000)) == OPUS_OK;
            ok = ok && opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(3)) == OPUS_OK;
            ok = ok && opus_encoder_ctl(encoder, OPUS_SET_INBAND_FEC(1)) == OPUS_OK;
            ok = ok && opus_encoder_ctl(encoder, OPUS_SET_PACKET_LOSS_PERC(10)) == OPUS_OK;
            if (!ok) {
                opus_encoder_destroy(encoder);
                encoder = nullptr;
            }
        }
    }
    ~Impl() {
        if (encoder) opus_encoder_destroy(encoder);
        if (decoder) opus_decoder_destroy(decoder);
        erase_secret(decoded.data(), decoded.size() * sizeof(decoded[0]));
        previous_sample = 0;
    }
};
CallAudio::CallAudio(bool caller) : impl_(std::make_unique<Impl>(caller)) {}
CallAudio::~CallAudio() = default;
bool CallAudio::ready() const { return impl_->encoder && impl_->decoder; }
bool CallAudio::encode(const AudioFrame& pcm, bool muted, Bytes& rtp) {
    platform::ScopedSlowTrace trace("call/opus-encode");
    rtp.clear();
    auto& s = *impl_;
    if (!ready()) return false;
    std::array<unsigned char, 1275> encoded{};
    AudioFrame silence{};
    const int size = opus_encode(s.encoder, muted ? silence.data() : pcm.data(), kCallFrameSamples,
                                 encoded.data(), encoded.size());
    if (size <= 0) return false;
    rtp.reserve(size + 20);
    rtp.push_back(0x90);
    rtp.push_back(111);
    be(rtp, s.outgoing_seq, 2);
    be(rtp, s.timestamp, 4);
    be(rtp, s.outgoing_ssrc, 4);
    // WebRTC transport-wide sequence number extension, id1, two bytes.
    be(rtp, 0xbede, 2);
    be(rtp, 1, 2);
    rtp.push_back(0x11);
    be(rtp, s.outgoing_seq, 2);
    rtp.push_back(0);
    rtp.insert(rtp.end(), encoded.begin(), encoded.begin() + size);
    ++s.outgoing_seq;
    s.timestamp += 960;
    ++s.stats.sent;
    return true;
}
bool CallAudio::receive(const Bytes& rtp, std::uint64_t now) {
    auto& s = *impl_;
    if (!ready()) return false;
    const auto bad = [&](unsigned reason) {
        ++s.stats.invalid;
        // Header fields only (no payload): which format an official peer used
        // for the packets rejected at call start.
        if (s.stats.invalid <= 8) {
            char line[80];
            std::snprintf(line, sizeof(line), "call/rtp-bad reason=%u pt=%u len=%u", reason,
                          rtp.size() >= 2 ? unsigned(rtp[1] & 0x7f) : 0u, unsigned(rtp.size()));
            platform::record_diagnostic_event(line,
                                              rtp.size() >= 12 ? number(rtp.data() + 8, 4) : 0);
        }
        return false;
    };
    if (rtp.size() < 4 || rtp.size() > 1452 || (rtp[0] >> 6) != 2) return bad(1);
    // RTCP shares the audio transport but is not an Opus payload.
    if (rtp[1] >= 192 && rtp[1] <= 223) return s.rtcp.received_control(rtp, now);
    if (rtp.size() < 12) return bad(2);
    if ((rtp[1] & 0x7f) != 111) return bad(3);
    if (number(rtp.data() + 8, 4) != s.incoming_ssrc) return bad(4);
    std::size_t at = 12 + 4 * (rtp[0] & 15), end = rtp.size();
    if (at > end) return bad(5);
    if (rtp[0] & 0x10) {
        if (end - at < 4) return bad(6);
        const auto length = 4 + 4 * number(rtp.data() + at + 2, 2);
        if (length > end - at) return bad(6);
        at += length;
    }
    if (rtp[0] & 0x20) {
        if (!rtp.back() || rtp.back() > end - at) return bad(7);
        end -= rtp.back();
    }
    if (at >= end || end - at > 1275) return bad(8);
    const int samples = opus_packet_get_nb_samples(
        rtp.data() + at, static_cast<opus_int32>(end - at), kCallSampleRate);
    if (samples <= 0 || samples > 1920) return bad(9);
    s.rtcp.received_rtp(rtp, now);
    const auto seq = static_cast<std::uint16_t>(number(rtp.data() + 2, 2));
    if (s.have_first && now - s.last_receive > 400) {
        ++s.stats.outages;
        s.stats.outage_ms += static_cast<std::uint32_t>(now - s.last_receive);
        s.have_first = false;
        s.started = false;
        s.packets.clear();
        s.decoded_at = s.decoded_count = 0;
        opus_decoder_ctl(s.decoder, OPUS_RESET_STATE);
    }
    if (!s.have_first) {
        s.have_first = true;
        s.expected_seq = seq;
        s.start_at = now + 60;
    }
    int difference = sequence_difference(seq, s.expected_seq);
    if (difference < 0) {
        if (!s.started && difference >= -3)
            s.expected_seq = seq;
        else {
            ++s.stats.late;
            return false;
        }
    }
    if (difference > 31) {
        // A scheduler/network gap must not force hundreds of ms of PLC or
        // reject every fresh packet until the old window finally expires.
        s.stats.trimmed_packets += s.packets.size();
        ++s.stats.trim_events;
        s.packets.clear();
        s.decoded_at = s.decoded_count = 0;
        s.expected_seq = seq;
        s.started = false;
        s.start_at = now + 40;
        opus_decoder_ctl(s.decoder, OPUS_RESET_STATE);
        s.fade_next = true;
    }
    if (std::any_of(s.packets.begin(), s.packets.end(),
                    [&](const Impl::Packet& p) { return p.seq == seq; }))
        return false;
    if (s.packets.size() >= 32) {
        ++s.stats.late;
        return false;
    }
    Impl::Packet packet{seq, number(rtp.data() + 4, 4), Bytes(rtp.begin() + at, rtp.begin() + end),
                        static_cast<unsigned>(samples)};
    auto it = std::find_if(s.packets.begin(), s.packets.end(), [&](const Impl::Packet& p) {
        return sequence_difference(p.seq, s.expected_seq) >
               sequence_difference(seq, s.expected_seq);
    });
    s.packets.insert(it, std::move(packet));
    s.limit_delay(now);
    s.last_receive = now;
    ++s.stats.received;
    if (samples == 320)
        ++s.stats.duration_20;
    else if (samples == 640)
        ++s.stats.duration_40;
    else if (samples == 960)
        ++s.stats.duration_60;
    else if (samples == 1920)
        ++s.stats.duration_120;
    else
        ++s.stats.duration_other;
    return true;
}
void CallAudio::play(std::uint64_t now, AudioFrame& pcm) {
    pcm.fill(0);
    auto& s = *impl_;
    if (!ready() || !s.have_first || now < s.start_at || now - s.last_receive > 400) return;
    s.started = true;
    std::size_t filled = 0;
    while (filled < pcm.size()) {
        if (s.decoded_at == s.decoded_count) {
            platform::ScopedSlowTrace trace("call/opus-decode");
            int count = 0;
            if (!s.packets.empty() && s.packets.front().seq == s.expected_seq) {
                auto packet = std::move(s.packets.front());
                s.packets.pop_front();
                count = opus_decode(s.decoder, packet.opus.data(),
                                    static_cast<opus_int32>(packet.opus.size()), s.decoded.data(),
                                    s.decoded.size(), 0);
                if (count > 0) s.last_samples = count;
            } else {
                // Recover a missing packet from the next packet's in-band FEC
                // when present; otherwise Opus synthesizes concealment audio.
                const auto* next = !s.packets.empty() && sequence_difference(s.packets.front().seq,
                                                                             s.expected_seq) == 1
                                       ? &s.packets.front()
                                       : nullptr;
                count = opus_decode(s.decoder, next ? next->opus.data() : nullptr,
                                    next ? static_cast<opus_int32>(next->opus.size()) : 0,
                                    s.decoded.data(), s.last_samples, next ? 1 : 0);
                ++s.stats.concealed;
            }
            ++s.expected_seq;
            s.decoded_at = 0;
            if (count <= 0 || count > int(s.decoded.size())) {
                s.decoded.fill(0);
                count = kCallFrameSamples;
                ++s.stats.invalid;
            }
            s.decoded_count = static_cast<std::size_t>(count);
            // Do not run an unbounded catch-up loop after jitter/stalls.
            while (!s.packets.empty() &&
                   sequence_difference(s.packets.front().seq, s.expected_seq) < 0)
                s.packets.pop_front();
        }
        const auto amount = std::min(pcm.size() - filled, s.decoded_count - s.decoded_at);
        std::copy_n(s.decoded.data() + s.decoded_at, amount, pcm.data() + filled);
        s.decoded_at += amount;
        filled += amount;
    }
    if (s.fade_next) {
        // A bounded catch-up must not introduce a full-scale discontinuity.
        constexpr int fade = kCallSampleRate * 5 / 1000;
        for (int i = 0; i < fade; ++i)
            pcm[i] = static_cast<std::int16_t>(
                (int(s.previous_sample) * (fade - i) + int(pcm[i]) * (i + 1)) / (fade + 1));
        s.fade_next = false;
    }
    s.previous_sample = pcm.back();
}
AudioStats CallAudio::stats() const {
    auto stats = impl_->stats;
    stats.queued_ms = impl_->buffered_samples() * 1000 / kCallSampleRate;
    return stats;
}
bool CallAudio::feedback(std::uint64_t now, Bytes& rtcp) { return impl_->rtcp.feedback(now, rtcp); }
}  // namespace tg3ds::calls
