#include "tg3ds/ui/qr_code.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <vector>

namespace tg3ds::ui {
namespace {

constexpr int kDataCodewords = 108;
constexpr int kBlocks = 4;
constexpr int kBlockData = 27;
constexpr int kEccPerBlock = 16;
constexpr int kRawCodewords = 172;
constexpr std::size_t kMaxPayloadBytes = 106;

void append_bits(std::vector<bool>& bits, std::uint32_t value, int width) {
    for (int shift = width - 1; shift >= 0; --shift) {
        bits.push_back(((value >> shift) & 1U) != 0);
    }
}

std::uint8_t gf_multiply(std::uint8_t x, std::uint8_t y) {
    int result = 0;
    for (int bit = 7; bit >= 0; --bit) {
        result = (result << 1) ^ ((result >> 7) * 0x11d);
        result ^= ((y >> bit) & 1U) * x;
    }
    return static_cast<std::uint8_t>(result);
}

std::array<std::uint8_t, kEccPerBlock> rs_divisor() {
    std::array<std::uint8_t, kEccPerBlock> result{};
    result.back() = 1;
    std::uint8_t root = 1;
    for (int degree = 0; degree < kEccPerBlock; ++degree) {
        for (std::size_t index = 0; index < result.size(); ++index) {
            result[index] = gf_multiply(result[index], root);
            if (index + 1 < result.size()) {
                result[index] ^= result[index + 1];
            }
        }
        root = gf_multiply(root, 0x02);
    }
    return result;
}

std::array<std::uint8_t, kEccPerBlock> rs_remainder(
    const std::array<std::uint8_t, kBlockData>& data,
    const std::array<std::uint8_t, kEccPerBlock>& divisor) {
    std::array<std::uint8_t, kEccPerBlock> remainder{};
    for (const std::uint8_t byte : data) {
        const std::uint8_t factor = byte ^ remainder.front();
        std::move(remainder.begin() + 1, remainder.end(), remainder.begin());
        remainder.back() = 0;
        for (std::size_t index = 0; index < remainder.size(); ++index) {
            remainder[index] ^= gf_multiply(divisor[index], factor);
        }
    }
    return remainder;
}

class MatrixBuilder {
public:
    explicit MatrixBuilder(QrCode& qr) : qr_(qr) {
        qr_.modules.fill(0);
        function_.fill(false);
    }

    void build(const std::array<std::uint8_t, kRawCodewords>& codewords) {
        for (int position = 0; position < QrCode::kSize; ++position) {
            set_function(6, position, position % 2 == 0);
            set_function(position, 6, position % 2 == 0);
        }
        draw_finder(3, 3);
        draw_finder(QrCode::kSize - 4, 3);
        draw_finder(3, QrCode::kSize - 4);
        draw_alignment(34, 34);
        draw_format(0);
        draw_data(codewords);
    }

private:
    static constexpr std::size_t index(int x, int y) {
        return static_cast<std::size_t>(y * QrCode::kSize + x);
    }

    void set_function(int x, int y, bool dark) {
        qr_.modules[index(x, y)] = dark ? 1 : 0;
        function_[index(x, y)] = true;
    }

    void draw_finder(int center_x, int center_y) {
        for (int dy = -4; dy <= 4; ++dy) {
            for (int dx = -4; dx <= 4; ++dx) {
                const int x = center_x + dx;
                const int y = center_y + dy;
                if (x < 0 || x >= QrCode::kSize || y < 0 ||
                    y >= QrCode::kSize) {
                    continue;
                }
                const int distance = std::max(std::abs(dx), std::abs(dy));
                set_function(x, y, distance != 2 && distance != 4);
            }
        }
    }

    void draw_alignment(int center_x, int center_y) {
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                set_function(center_x + dx, center_y + dy,
                             std::max(std::abs(dx), std::abs(dy)) != 1);
            }
        }
    }

    void draw_format(int mask) {
        // Error-correction level M has format value 00.
        const int data = mask;
        int remainder = data;
        for (int bit = 0; bit < 10; ++bit) {
            remainder = (remainder << 1) ^
                        ((remainder >> 9) * 0x537);
        }
        const int bits = ((data << 10) | remainder) ^ 0x5412;
        const auto value = [bits](int bit) {
            return ((bits >> bit) & 1) != 0;
        };
        for (int bit = 0; bit <= 5; ++bit) {
            set_function(8, bit, value(bit));
        }
        set_function(8, 7, value(6));
        set_function(8, 8, value(7));
        set_function(7, 8, value(8));
        for (int bit = 9; bit < 15; ++bit) {
            set_function(14 - bit, 8, value(bit));
        }
        for (int bit = 0; bit < 8; ++bit) {
            set_function(QrCode::kSize - 1 - bit, 8, value(bit));
        }
        for (int bit = 8; bit < 15; ++bit) {
            set_function(8, QrCode::kSize - 15 + bit, value(bit));
        }
        set_function(8, QrCode::kSize - 8, true);
    }

    void draw_data(
        const std::array<std::uint8_t, kRawCodewords>& codewords) {
        std::size_t bit_index = 0;
        for (int right = QrCode::kSize - 1; right >= 1; right -= 2) {
            if (right == 6) right = 5;
            for (int vertical = 0; vertical < QrCode::kSize; ++vertical) {
                const bool upward = ((right + 1) & 2) == 0;
                const int y = upward ? QrCode::kSize - 1 - vertical
                                     : vertical;
                for (int column = 0; column < 2; ++column) {
                    const int x = right - column;
                    if (function_[index(x, y)]) continue;
                    bool dark = false;
                    if (bit_index < codewords.size() * 8U) {
                        dark = ((codewords[bit_index >> 3U] >>
                                 (7U - (bit_index & 7U))) & 1U) != 0;
                    }
                    // Fixed mask 0. Remainder bits are data modules too and
                    // therefore receive the mask after their zero value.
                    dark ^= ((x + y) & 1) == 0;
                    qr_.modules[index(x, y)] = dark ? 1 : 0;
                    ++bit_index;
                }
            }
        }
    }

    QrCode& qr_;
    std::array<bool, QrCode::kSize * QrCode::kSize> function_{};
};

}  // namespace

bool encode_qr_payload(const std::string& payload, QrCode& qr,
                       std::string& error) {
    error.clear();
    qr.modules.fill(0);
    if (payload.empty() || payload.size() > kMaxPayloadBytes) {
        error = "QR payload is too large";
        return false;
    }

    std::vector<bool> bits;
    bits.reserve(kDataCodewords * 8U);
    append_bits(bits, 0x4, 4);  // byte mode
    append_bits(bits, static_cast<std::uint32_t>(payload.size()), 8);
    for (const unsigned char byte : payload) append_bits(bits, byte, 8);
    const std::size_t capacity = kDataCodewords * 8U;
    for (int count = 0; count < 4 && bits.size() < capacity; ++count) {
        bits.push_back(false);
    }
    while ((bits.size() & 7U) != 0) bits.push_back(false);

    std::array<std::uint8_t, kDataCodewords> data{};
    std::size_t byte_count = bits.size() / 8U;
    for (std::size_t bit = 0; bit < bits.size(); ++bit) {
        if (bits[bit]) {
            data[bit >> 3U] |=
                static_cast<std::uint8_t>(1U << (7U - (bit & 7U)));
        }
    }
    for (std::size_t index = byte_count; index < data.size(); ++index) {
        data[index] = ((index - byte_count) & 1U) == 0 ? 0xecU : 0x11U;
    }

    const auto divisor = rs_divisor();
    std::array<std::array<std::uint8_t, kBlockData>, kBlocks> blocks{};
    std::array<std::array<std::uint8_t, kEccPerBlock>, kBlocks> ecc{};
    for (int block = 0; block < kBlocks; ++block) {
        std::copy_n(data.begin() + block * kBlockData, kBlockData,
                    blocks[block].begin());
        ecc[block] = rs_remainder(blocks[block], divisor);
    }
    std::array<std::uint8_t, kRawCodewords> interleaved{};
    std::size_t output = 0;
    for (int index = 0; index < kBlockData; ++index) {
        for (int block = 0; block < kBlocks; ++block) {
            interleaved[output++] = blocks[block][index];
        }
    }
    for (int index = 0; index < kEccPerBlock; ++index) {
        for (int block = 0; block < kBlocks; ++block) {
            interleaved[output++] = ecc[block][index];
        }
    }
    MatrixBuilder(qr).build(interleaved);
    return true;
}

bool encode_login_qr(const std::string& payload, QrCode& qr,
                     std::string& error) {
    return encode_qr_payload(payload, qr, error);
}

}  // namespace tg3ds::ui
