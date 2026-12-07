#include "tg3ds/ui/media_format.hpp"
#include <array>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

namespace tg3ds::ui {
MediaFormat media_format_from_header(const std::uint8_t* b, std::size_t n) {
    if (b == nullptr) return MediaFormat::Unknown;
    const auto match = [b, n](std::size_t offset, const char* text, std::size_t length) {
        return offset <= n && length <= n - offset && std::memcmp(b + offset, text, length) == 0;
    };
    if (match(0, "GIF87a", 6) || match(0, "GIF89a", 6)) return MediaFormat::Gif;
    if (n >= 3 && b[0] == 0xff && b[1] == 0xd8 && b[2] == 0xff) return MediaFormat::Jpeg;
    if (match(0, "\211PNG\r\n\032\n", 8)) return MediaFormat::Png;
    if (match(0, "RIFF", 4) && match(8, "WEBP", 4)) return MediaFormat::Webp;
    if (match(0, "RIFF", 4) && match(8, "WAVE", 4)) return MediaFormat::Wav;
    if (match(4, "ftyp", 4)) return MediaFormat::Mp4;
    if (n >= 4 && b[0] == 0x1a && b[1] == 0x45 && b[2] == 0xdf && b[3] == 0xa3) return MediaFormat::Webm;
    if (match(0, "OggS", 4) && n > 27) {
        const std::size_t packet = 27 + b[26];
        if (match(packet, "OpusHead", 8)) return MediaFormat::Opus;
        if (match(packet, "\001vorbis", 7)) return MediaFormat::Vorbis;
        if (match(packet, "\200theora", 7)) return MediaFormat::Theora;
    }
    if (match(0, "ID3", 3) || (n >= 4 && b[0] == 0xff && (b[1] & 0xe0) == 0xe0 &&
        (b[1] & 0x18) != 0x08 && (b[1] & 0x06) != 0 && (b[2] & 0xf0) != 0xf0 &&
        (b[2] & 0x0c) != 0x0c)) return MediaFormat::Mp3;
    return MediaFormat::Unknown;
}
MediaFileInfo inspect_media_file(const std::string& path) {
    MediaFileInfo result;
    struct stat info{};
    if (path.empty() || stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0) return result;
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) return result;
    std::array<std::uint8_t, 512> header{};
    const std::size_t count = std::fread(header.data(), 1, header.size(), file);
    std::fclose(file);
    result.available = count > 0;
    result.bytes = info.st_size;
    result.format = media_format_from_header(header.data(), count);
    return result;
}
bool media_format_is_audio(MediaFormat f) {
    return f == MediaFormat::Opus || f == MediaFormat::Vorbis || f == MediaFormat::Mp3 || f == MediaFormat::Wav;
}
bool media_format_is_image(MediaFormat f) {
    return f == MediaFormat::Jpeg || f == MediaFormat::Png || f == MediaFormat::Webp;
}
const char* media_format_name(MediaFormat f) {
    switch (f) {
        case MediaFormat::Opus: return "Ogg Opus";
        case MediaFormat::Vorbis: return "Ogg Vorbis";
        case MediaFormat::Mp3: return "MP3";
        case MediaFormat::Wav: return "WAV";
        case MediaFormat::Gif: return "GIF";
        case MediaFormat::Jpeg: return "JPEG";
        case MediaFormat::Png: return "PNG";
        case MediaFormat::Webp: return "WebP";
        case MediaFormat::Mp4: return "MP4";
        case MediaFormat::Webm: return "WebM";
        case MediaFormat::Theora: return "Ogg Theora";
        case MediaFormat::Unknown: return "File";
    }
    return "File";
}
}  // namespace tg3ds::ui
