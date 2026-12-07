#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tg3ds::ui {

// A match inside the packed Twemoji resource. byte_width is the complete
// UTF-8 grapheme span (including optional VS16 selectors), while entry_index
// is the stable key used to fetch the corresponding PNG payload lazily.
struct EmojiPackMatch {
    std::size_t entry_index = 0;
    std::size_t byte_width = 0;
    std::uint8_t component_count = 0;
};

// Read-only index for the checked Twemoji resource in RomFS. Loading reads
// only the compact key/offset table; individual PNGs remain in the pack until
// the renderer encounters them on screen.
class EmojiPack {
   public:
    static constexpr std::size_t kMaxComponents = 9;

    bool load(const std::string& path, std::string* error = nullptr);
    void clear();

    bool loaded() const;
    std::size_t size() const;

    std::optional<EmojiPackMatch> match(const std::string& value,
                                        std::size_t offset) const;
    bool read_png(std::size_t entry_index,
                  std::vector<std::uint8_t>& output) const;
    bool png_location(std::size_t entry_index, std::string& path,
                       std::int64_t& offset, std::size_t& length) const;

   private:
    struct Entry {
        std::array<std::uint32_t, kMaxComponents> codepoints{};
        std::uint8_t length = 0;
        std::uint32_t png_offset = 0;
        std::uint32_t png_size = 0;
    };

    std::string path_;
    std::vector<Entry> entries_;
};

}  // namespace tg3ds::ui
