#include "tg3ds/mtproto/compression.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

#include <zlib.h>

namespace tg3ds::mtproto {
namespace {

constexpr std::size_t kChunkSize = 4096;
constexpr std::size_t kMaximumUnpackedSize = 256 * 1024;

}  // namespace

bool unpack_gzip_packed(const std::vector<std::uint8_t>& packed,
                        std::vector<std::uint8_t>& unpacked,
                        std::string& error) {
    unpacked.clear();
    if (packed.empty() || packed.size() > std::numeric_limits<uInt>::max()) {
        error = "Telegram returned an invalid compressed response";
        return false;
    }

    z_stream stream{};
    stream.next_in = const_cast<Bytef*>(
        reinterpret_cast<const Bytef*>(packed.data()));
    stream.avail_in = static_cast<uInt>(packed.size());
    if (inflateInit2(&stream, MAX_WBITS + 16) != Z_OK) {
        error = "Compressed response decoder could not start";
        return false;
    }

    int status = Z_OK;
    while (status == Z_OK) {
        const std::size_t used = unpacked.size();
        if (used >= kMaximumUnpackedSize) {
            inflateEnd(&stream);
            unpacked.clear();
            error = "Telegram compressed response is too large";
            return false;
        }

        const std::size_t capacity =
            std::min(kChunkSize, kMaximumUnpackedSize - used);
        unpacked.resize(used + capacity);
        stream.next_out = reinterpret_cast<Bytef*>(unpacked.data() + used);
        stream.avail_out = static_cast<uInt>(capacity);
        status = inflate(&stream, Z_NO_FLUSH);
        unpacked.resize(used + capacity - stream.avail_out);
    }

    inflateEnd(&stream);
    if (status != Z_STREAM_END) {
        unpacked.clear();
        error = "Telegram returned an invalid compressed response";
        return false;
    }
    return true;
}

}  // namespace tg3ds::mtproto
