#if __has_include(<opus/opus.h>)
#include <opus/opus.h>
#else
#include <opus.h>
#endif

#include <cassert>
#include <algorithm>
#include <iostream>
#include <vector>

#include "tg3ds/calls/audio.hpp"
using namespace tg3ds::calls;

Bytes packet(unsigned duration_ms, unsigned seq) {
    int error = 0;
    auto* encoder = opus_encoder_create(48000, 2, OPUS_APPLICATION_VOIP, &error);
    assert(encoder && error == OPUS_OK);
    std::vector<opus_int16> pcm(duration_ms * 48 * 2, 2000);
    std::array<unsigned char, 1275> compressed{};
    const auto n =
        opus_encode(encoder, pcm.data(), duration_ms * 48, compressed.data(), compressed.size());
    opus_encoder_destroy(encoder);
    assert(n > 0);
    Bytes rtp{0x80,
              111,
              static_cast<unsigned char>(seq >> 8),
              static_cast<unsigned char>(seq),
              0,
              0,
              0,
              0,
              0,
              0,
              0,
              2};
    rtp.insert(rtp.end(), compressed.begin(), compressed.begin() + n);
    return rtp;
}
void steady_timing(const std::vector<unsigned>& durations, unsigned jitter) {
    CallAudio audio(false);
    std::vector<Bytes> packets;
    unsigned timestamp = 0;
    for (unsigned seq = 0; seq < durations.size(); ++seq) {
        auto p = packet(durations[seq], seq);
        for (unsigned byte = 0; byte < 4; ++byte)
            p[4 + byte] = static_cast<unsigned char>(timestamp >> ((3 - byte) * 8));
        timestamp += durations[seq] * 48;
        packets.push_back(std::move(p));
    }
    unsigned seq = 0, sample_clock = 1001, next_receive = 1001;
    AudioFrame output{};
    for (unsigned now = 1000; seq < packets.size(); ++now) {
        // Input is pumped before the DAC, as in the real worker. A packet
        // arriving 1 ms early can cross a 20 ms DAC boundary.
        if (now == next_receive) {
            const bool accepted = audio.receive(packets[seq], now);
            if (!accepted) std::cerr << "steady late: jitter=" << jitter << " seq=" << seq
                                      << " time=" << now << '\n';
            assert(accepted);
            sample_clock += durations[seq++];
            next_receive = sample_clock - (seq % 2 ? jitter : 0);
        }
        if (now % 20 == 0) audio.play(now, output);
        const auto limit = durations.front() == 120 ||
                                   std::find(durations.begin(), durations.end(), 120) != durations.end()
                               ? 200u : 180u;
        assert(audio.stats().queued_ms <= limit);
    }
    const auto stats = audio.stats();
    assert(stats.received == packets.size() && stats.late == 0 && stats.concealed == 0);
    assert(stats.trim_events == 0 && stats.outages == 0);
}
void burst_then_steady(unsigned duration) {
    CallAudio audio(false);
    AudioFrame output{};
    assert(audio.receive(packet(duration, 0), 1000));
    audio.play(1060, output); // Seal the initial sequence window before a burst.
    for (unsigned seq = 1; seq <= 16; ++seq)
        assert(audio.receive(packet(duration, seq), 1080));
    const auto baseline = audio.stats();
    assert(baseline.trim_events > 0);
    assert(baseline.queued_ms <= (duration == 120 ? 200u : 180u));
    // Rebuffering must not reopen the retired initial sequence window.
    const auto last_retired = 16 - baseline.queued_ms / duration;
    assert(!audio.receive(packet(duration, last_retired), 1081));
    unsigned next = 1;
    for (unsigned now = 1080; now <= 1080 + 8 * duration + 1; ++now) {
        if (next <= 8 && now == 1080 + next * duration + (next % 2)) {
            assert(audio.receive(packet(duration, 16 + next), now));
            ++next;
        }
        if (now % 20 == 0) audio.play(now, output);
    }
    const auto stats = audio.stats();
    assert(stats.received == baseline.received + 8 && stats.late == baseline.late + 1);
    assert(stats.concealed == 0 && stats.outages == 0);
}
int main() {
    for (unsigned duration : {20u, 60u, 120u})
        for (unsigned jitter : {0u, 1u, 2u, 4u, 8u, 12u})
            steady_timing(std::vector<unsigned>(40, duration), jitter);
    for (unsigned jitter : {0u, 1u, 8u}) {
        std::vector<unsigned> switched(12, 120);
        switched.insert(switched.end(), 36, 20);
        switched.insert(switched.end(), 12, 120);
        switched.insert(switched.end(), 36, 20);
        steady_timing(switched, jitter);
    }
    for (unsigned duration : {20u, 60u, 120u}) burst_then_steady(duration);
    // Speech arriving while output is still starting must never retain the
    // whole setup interval as a permanent conversation delay.
    for (unsigned startup_ms : {300u, 1000u, 3000u}) {
        CallAudio starting(false);
        for (unsigned time = 0; time < startup_ms; time += 20)
            assert(starting.receive(packet(20, time / 20), 1000 + time));
        assert(starting.stats().trim_events > 0);
        assert(starting.stats().queued_ms <= 180);
        AudioFrame output{};
        for (unsigned time = 0; time < 180; time += 20)
            starting.play(1000 + startup_ms + time, output);
        assert(starting.stats().queued_ms == 0 && starting.stats().invalid == 0);
    }
    for (unsigned duration : {20u, 60u, 120u}) {
        CallAudio audio(false);
        for (unsigned seq = 0; seq < 32; ++seq) {
            assert(audio.receive(packet(duration, seq), 1000 + seq));
            assert(audio.stats().queued_ms <= (duration == 120 ? 200u : 180u));
        }
        assert(audio.stats().trim_events > 0);
        assert(audio.stats().trimmed_packets > 0);
        assert(audio.stats().max_queued_ms <= (duration == 120 ? 200u : 180u));
        AudioFrame pcm{};
        for (unsigned i = 0; i < 12; ++i) audio.play(1100 + i * 20, pcm);
        assert(audio.stats().queued_ms == 0);
        assert(audio.stats().invalid == 0);
    }
    CallAudio audio(false);
    assert(audio.receive(packet(20, 0), 1000));
    AudioFrame pcm{};
    audio.play(1060, pcm);
    // A large forward jump recovers promptly without waiting 400 ms. Late
    // packets from the retired window cannot drag playback backwards.
    assert(audio.receive(packet(20, 100), 1080));
    assert(!audio.receive(packet(20, 2), 1081));
    audio.play(1120, pcm);
    assert(audio.stats().concealed == 0 && audio.stats().queued_ms == 0);
    // A smaller sparse gap must also fit the duration budget, counting PLC.
    assert(audio.receive(packet(120, 120), 1140));
    audio.play(1160, pcm);
    assert(audio.stats().queued_ms <= 180 && audio.stats().concealed == 0);
    // Missing slots inside a sorted queue also cost playout time, even when
    // the first packet is exactly the expected sequence.
    CallAudio sparse(false);
    assert(sparse.receive(packet(20, 0), 1000));
    assert(sparse.receive(packet(20, 20), 1020));
    sparse.play(1080, pcm);
    assert(sparse.stats().concealed == 0 && sparse.stats().queued_ms == 0);
    // Sequence wrap is continuity, not a clock reset.
    CallAudio wrap(false);
    assert(wrap.receive(packet(20, 65535), 1000));
    assert(wrap.receive(packet(20, 0), 1020));
    wrap.play(1060, pcm);
    wrap.play(1080, pcm);
    assert(wrap.stats().trim_events == 0 && wrap.stats().concealed == 0);
    std::cout << "CALL AUDIO PASS: 20/60/120 ms burst duration cap, bounded catch-up, sparse loss, "
                 "forward resync, late rejection and sequence wrap; 1-12 ms DAC-boundary jitter, "
                 "120/20 ms switches, burst recovery with retired-sequence rejection\n";
}
