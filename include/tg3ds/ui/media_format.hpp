#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace tg3ds::ui {
enum class MediaFormat { Unknown, Opus, Vorbis, Mp3, Wav, Gif, Jpeg, Png, Webp, Mp4, Webm, Theora };
struct MediaFileInfo {
    MediaFormat format = MediaFormat::Unknown;
    std::int64_t bytes = 0;
    bool available = false;
};
MediaFormat media_format_from_header(const std::uint8_t* bytes, std::size_t count);
MediaFileInfo inspect_media_file(const std::string& path);
const char* media_format_name(MediaFormat format);
bool media_format_is_audio(MediaFormat format);
bool media_format_is_image(MediaFormat format);
}  // namespace tg3ds::ui
