#include <cassert>
#include <iostream>
#include <random>

#include "tg3ds/calls/rtcp.hpp"
using namespace tg3ds::calls;
static unsigned number(const Bytes& b, unsigned at, unsigned size) {
    unsigned v = 0;
    while (size--) v = (v << 8) | b.at(at++);
    return v;
}
static Bytes packet(unsigned seq, unsigned timestamp) {
    return {0x90,
            111,
            static_cast<std::uint8_t>(seq >> 8),
            static_cast<std::uint8_t>(seq),
            static_cast<std::uint8_t>(timestamp >> 24),
            static_cast<std::uint8_t>(timestamp >> 16),
            static_cast<std::uint8_t>(timestamp >> 8),
            static_cast<std::uint8_t>(timestamp),
            0,
            0,
            0,
            1,
            0xbe,
            0xde,
            0,
            1,
            0x11,
            static_cast<std::uint8_t>(seq >> 8),
            static_cast<std::uint8_t>(seq),
            0,
            0};
}
int main() {
    CallRtcp reports(true);
    Bytes out;
    reports.received_rtp(packet(65534, 0), 1000);
    reports.received_rtp(packet(0, 1920), 1040);  // missing 65535 across sequence wrap
    reports.received_rtp(packet(0, 1920), 1041);  // duplicate cannot inflate RR count
    assert(reports.feedback(1050, out));
    assert(out.size() == 48 && out[1] == 201 && number(out, 12, 1) == 85 &&
           number(out, 13, 3) == 1);
    assert(number(out, 16, 4) == 65536 && out[33] == 202);
    assert(reports.feedback(1051, out));
    // Independent inspection of transport-cc header, 2-bit vector and deltas.
    assert(out[0] == 0x8f && out[1] == 205 && number(out, 2, 2) * 4 + 4 == out.size());
    assert(number(out, 12, 2) == 65534 && number(out, 14, 2) == 3);
    assert(number(out, 16, 3) == 15 && number(out, 20, 2) == 0xd100);
    assert(out[22] == 160 && out[23] == 160);  // 40ms from reference, then 40ms gap
    assert(!reports.feedback(1060, out));
    // Out-of-order packet arrival creates a signed large delta, not a huge delay.
    reports.received_rtp(packet(2, 3840), 1080);
    reports.received_rtp(packet(1, 2880), 1090);
    assert(reports.feedback(1160, out) && number(out, 12, 2) == 1 && number(out, 14, 2) == 2);
    assert(number(out, 20, 2) == 0xd800);  // small positive, large negative
    assert(number(out, 23, 2) == 65536 - 40);
    // Last sender report and monotonic delay echoed in RFC3550 RR block.
    Bytes sr = {0x80, 200,  0, 6, 0, 0, 0, 1, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc,
                0xde, 0xf0, 0, 0, 0, 0, 0, 0, 0,    0,    0,    0,    0,    0};
    assert(reports.received_control(sr, 1500));
    assert(reports.feedback(2500, out) && number(out, 24, 4) == 0x56789abc &&
           number(out, 28, 4) == 65536);
    for (unsigned n = 0; n < sr.size(); ++n)
        assert(!reports.received_control(Bytes(sr.begin(), sr.begin() + n), 2000));
    std::mt19937 rng(942);
    for (unsigned i = 0; i < 10000; ++i) {
        Bytes b(rng() % 1500);
        for (auto& c : b) c = rng();
        reports.received_rtp(b, 3000 + i);
        (void)reports.received_control(b, 3000 + i);
        (void)reports.feedback(3000 + i, out);
        assert(out.size() < 500);
    }
    std::cout << "CALL RTCP PASS: loss/duplicates, sequence wrap, signed transport-cc timing, SR "
                 "delay, 10000 malformed inputs\n";
}
