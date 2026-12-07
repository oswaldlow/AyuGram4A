#include "tg3ds/app/voice_note.hpp"

#include <algorithm>
#include <cstdint>
#include <numeric>

namespace tg3ds::app::voice_note {

std::vector<std::uint8_t> pack_waveform_5bit(
    const std::vector<std::uint8_t>& waveform) {
    if (waveform.empty() || waveform.size() > kWaveformSamples) return {};
    const std::size_t byte_count = (waveform.size() * 5U + 7U) / 8U;
    std::vector<std::uint8_t> result(byte_count, 0);
    for (std::size_t index = 0; index < waveform.size(); ++index) {
        const std::size_t bit = index * 5U;
        const std::size_t byte = bit / 8U;
        const unsigned shift = static_cast<unsigned>(bit % 8U);
        const std::uint16_t value = static_cast<std::uint16_t>(
            waveform[index] & 0x1fU) << shift;
        result[byte] |= static_cast<std::uint8_t>(value & 0xffU);
        if (byte + 1U < result.size()) {
            result[byte + 1U] |= static_cast<std::uint8_t>(value >> 8U);
        }
    }
    return result;
}

std::vector<std::uint8_t> unpack_waveform_5bit(
    const std::vector<std::uint8_t>& packed) {
    if (packed.empty() || packed.size() > kMaximumPackedWaveformBytes) {
        return {};
    }
    const std::size_t count = std::min(
        kWaveformSamples, packed.size() * 8U / 5U);
    std::vector<std::uint8_t> result(count, 0);
    for (std::size_t index = 0; index < count; ++index) {
        const std::size_t bit = index * 5U;
        const std::size_t byte = bit / 8U;
        const unsigned shift = static_cast<unsigned>(bit % 8U);
        std::uint16_t value = packed[byte];
        if (byte + 1U < packed.size()) {
            value |= static_cast<std::uint16_t>(packed[byte + 1U]) << 8U;
        }
        result[index] = static_cast<std::uint8_t>((value >> shift) & 0x1fU);
    }
    return result;
}

std::vector<std::uint8_t> normalize_waveform(
    const std::vector<std::uint16_t>& peaks) {
    if (peaks.empty()) return {};
    const std::size_t count = std::min(kWaveformSamples, peaks.size());
    std::vector<std::uint16_t> reduced(count, 0);
    for (std::size_t output = 0; output < count; ++output) {
        const std::size_t begin = output * peaks.size() / count;
        const std::size_t end = std::max(
            begin + 1U, (output + 1U) * peaks.size() / count);
        for (std::size_t input = begin;
             input < std::min(end, peaks.size()); ++input) {
            reduced[output] = std::max(reduced[output], peaks[input]);
        }
    }

    const std::uint64_t sum = std::accumulate(
        reduced.begin(), reduced.end(), std::uint64_t{0});
    const std::uint32_t average = static_cast<std::uint32_t>(
        sum / std::max<std::size_t>(1U, reduced.size()));
    const std::uint32_t scale = std::max<std::uint32_t>(
        2500U, average * 18U / 10U);
    std::vector<std::uint8_t> result(reduced.size(), 0);
    for (std::size_t index = 0; index < reduced.size(); ++index) {
        result[index] = static_cast<std::uint8_t>(std::min<std::uint32_t>(
            31U, static_cast<std::uint32_t>(reduced[index]) * 31U / scale));
    }
    return result;
}

}  // namespace tg3ds::app::voice_note
