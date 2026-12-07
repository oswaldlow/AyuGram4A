#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iostream>

#include "call_echo_fixture.hpp"
#include "tg3ds/calls/echo.hpp"
using namespace tg3ds::calls;

void run(unsigned burst) {
    const auto start = std::chrono::steady_clock::now();
    const auto result = tg3ds::test::echo_quality();
    const auto elapsed =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::cout << "CALL ECHO burst=" << burst << ": " << result.attenuation_db
              << " dB delayed echo reduction, double-talk energy " << result.double_talk_energy
              << ", host " << elapsed / 1500 << " ms/frame (capture " << result.capture_us
              << " us)\n";
    assert(result.passed());
    std::cout << "CALL ECHO PASS: fixed-point delayed acoustic path and local speech\n";
}

void burst_equivalence() {
    EchoCanceller ordered, burst;
    assert(ordered.open() && burst.open());
    std::array<AudioFrame, 3> far{}, mic{}, reference{};
    for (unsigned batch = 0; batch < 100; ++batch) {
        for (unsigned j = 0; j < 3; ++j) {
            for (unsigned i = 0; i < 320; ++i) {
                far[j][i] =
                    static_cast<std::int16_t>(3000 * std::sin((batch * 960 + j * 320 + i) * 0.141));
                mic[j][i] = far[j][i] / 2;
            }
            reference[j] = mic[j];
            ordered.playback(far[j], (batch * 3 + j) * 20000);
            ordered.capture(reference[j], (batch * 3 + j) * 20000);
        }
        for (unsigned j = 0; j < 3; ++j) burst.playback(far[j], batch * 60000);
        for (unsigned j = 0; j < 3; ++j) {
            burst.capture(mic[j], (batch * 3 + j) * 20000);
            assert(mic[j] == reference[j]);
        }
    }
    burst.reset();
    AudioFrame silence{};
    burst.capture(silence, 9000000);
    assert(std::all_of(silence.begin(), silence.end(), [](auto x) { return x == 0; }));
    std::cout << "CALL ECHO PASS: three-buffer bursts exactly match ordered samples; reset clears "
                 "history\n";
}
int main() {
    run(1);
    burst_equivalence();
}
