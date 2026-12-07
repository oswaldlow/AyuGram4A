#pragma once

#include <algorithm>
#include <string>
#include <vector>

namespace tg3ds::ui::hint_diagnostics {
// Portable presentation diagnostics. The renderer records misses; the debug
// view and controller can read them without linking graphics or libctru.
inline std::vector<std::string>& store() {
    static std::vector<std::string> value;
    return value;
}
inline const std::vector<std::string>& entries() { return store(); }
inline void clear() { store().clear(); }
inline void record(const char* button, const char* label) {
    const std::string entry = std::string(button ? button : "?") + " " +
                              (label ? label : "?");
    auto& value = store();
    if (std::find(value.begin(), value.end(), entry) != value.end()) return;
    if (value.size() < 16) value.push_back(entry);
}
}  // namespace tg3ds::ui::hint_diagnostics
