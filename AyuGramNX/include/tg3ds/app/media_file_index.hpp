#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>

namespace tg3ds::app {

// Presentation-only metadata, including missing files. Transfer validation
// must still inspect the actual file. Call invalidate before modifying either
// the final file or its partial sibling; never cache a download integrity check.
class MediaFileIndex {
public:
    std::int64_t size(const std::string& path,
                      std::int64_t (*probe)(const std::string&)) {
        const auto it = sizes_.find(path);
        if (it != sizes_.end()) return it->second;
        const auto value = probe(path);
        if (sizes_.size() >= 2048) {
            sizes_.erase(order_.front());
            order_.pop_front();
        }
        sizes_[path] = value;
        order_.push_back(path);
        return value;
    }
    void invalidate(const std::string& path) {
        if (sizes_.erase(path) == 0) return;
        for (auto it = order_.begin(); it != order_.end(); ++it) {
            if (*it == path) { order_.erase(it); break; }
        }
    }
    void clear() { sizes_.clear(); order_.clear(); }
private:
    std::unordered_map<std::string, std::int64_t> sizes_;
    std::deque<std::string> order_;
};

}  // namespace tg3ds::app
