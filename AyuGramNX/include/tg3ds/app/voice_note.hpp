#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace tg3ds::app::voice_note {

constexpr std::size_t kWaveformSamples = 100;
constexpr std::size_t kMaximumPackedWaveformBytes =
    (kWaveformSamples * 5U + 7U) / 8U;

// Telegram stores voice-note amplitudes as consecutive little-endian 5-bit
// values. The UI works with unpacked 0..31 amplitudes; the outbox and TL layer
// retain the canonical packed representation.
std::vector<std::uint8_t> pack_waveform_5bit(
    const std::vector<std::uint8_t>& waveform);
std::vector<std::uint8_t> unpack_waveform_5bit(
    const std::vector<std::uint8_t>& packed);

// Reduces 100 Hz absolute PCM peaks to Telegram's 100-sample envelope and
// applies the same average-relative normalization used by Telegram Desktop.
std::vector<std::uint8_t> normalize_waveform(
    const std::vector<std::uint16_t>& peaks);

}  // namespace tg3ds::app::voice_note
