// AyuGram NX — mode switching and candidate paging over the two engines.

#include "input_method.hpp"

#include <cstring>

namespace sporegram::ime {

extern std::string g_pinyin_dict;
extern std::string g_pinyin_user;
extern std::string g_skk_dict;

void set_data_paths(const std::string& pinyin_dict, const std::string& pinyin_user,
                    const std::string& skk_dict) {
    g_pinyin_dict = pinyin_dict;
    g_pinyin_user = pinyin_user;
    g_skk_dict = skk_dict;
}

const char* mode_label(Mode mode) {
    switch (mode) {
        case Mode::Pinyin: return "中";
        case Mode::Japanese: return "あ";
        default: return "EN";
    }
}

namespace {

// Full-width punctuation for the CJK modes, the way a Chinese or Japanese
// keyboard types it. Anything not listed passes through unchanged.
const char* cjk_punctuation(Mode mode, const std::string& key) {
    struct Map { const char* key; const char* zh; const char* ja; };
    static constexpr Map kMap[] = {
        {",", "，", "、"}, {".", "。", "。"}, {"?", "？", "？"}, {"!", "！", "！"},
        {":", "：", "："}, {";", "；", "；"}, {"(", "（", "（"}, {")", "）", "）"},
        {"[", "【", "「"}, {"]", "】", "」"}, {"~", "～", "〜"}, {"\\", "、", "￥"},
        {"<", "《", "＜"}, {">", "》", "＞"}, {"\"", "“", "\""}, {"$", "￥", "＄"},
    };
    for (const Map& m : kMap) {
        if (key == m.key) return mode == Mode::Pinyin ? m.zh : m.ja;
    }
    return nullptr;
}

const std::vector<std::string>& empty_list() {
    static const std::vector<std::string> empty;
    return empty;
}

}  // namespace

InputMethod::InputMethod() = default;
InputMethod::~InputMethod() = default;

void InputMethod::set_mode(Mode mode) {
    if (Engine* e = engine()) e->cancel();
    mode_ = mode;
    selected_ = 0;
    // Engines are built on first use: the pinyin dictionary and SKK-JISYO
    // together are several megabytes nobody typing English needs in memory.
    if (mode_ == Mode::Pinyin && !pinyin_) pinyin_ = make_pinyin_engine();
    if (mode_ == Mode::Japanese && !japanese_) japanese_ = make_japanese_engine();
}

Engine* InputMethod::engine() const {
    switch (mode_) {
        case Mode::Pinyin: return pinyin_.get();
        case Mode::Japanese: return japanese_.get();
        default: return nullptr;
    }
}

bool InputMethod::composing() const {
    const Engine* e = engine();
    return e && e->composing();
}

bool InputMethod::ready() const {
    const Engine* e = engine();
    return !e || e->ready();
}

std::string InputMethod::preedit() const {
    const Engine* e = engine();
    return e ? e->preedit() : std::string{};
}

const std::vector<std::string>& InputMethod::candidates() const {
    const Engine* e = engine();
    return e ? e->candidates() : empty_list();
}

void InputMethod::move_selection(int delta) {
    const std::size_t count = candidates().size();
    if (count == 0) { selected_ = 0; return; }
    const long next = static_cast<long>(selected_) + delta;
    if (next < 0) selected_ = count - 1;
    else if (static_cast<std::size_t>(next) >= count) selected_ = 0;
    else selected_ = static_cast<std::size_t>(next);
}

bool InputMethod::feed(const std::string& key, std::string& commit) {
    commit.clear();
    Engine* e = engine();
    if (!e || key.size() != 1) return false;
    const char c = key[0];

    if (const char* punct = cjk_punctuation(mode_, key)) {
        // Punctuation ends the phrase: Chinese takes the best sentence,
        // Japanese keeps the kana as typed (converting is an explicit act).
        if (e->composing()) {
            commit = mode_ == Mode::Pinyin && !e->candidates().empty()
                         ? e->choose(0)
                         : e->commit_raw();
            if (mode_ == Mode::Pinyin && e->composing()) commit += e->commit_raw();
        }
        commit += punct;
        selected_ = 0;
        return true;
    }

    // Upper case is English inside a CJK mode, the shift-to-type-Latin habit
    // every phone IME has.
    if (c >= 'A' && c <= 'Z') return false;

    const bool fed = e->feed(c);
    if (fed) selected_ = 0;
    return fed;
}

bool InputMethod::backspace() {
    Engine* e = engine();
    if (!e || !e->composing()) return false;
    const bool r = e->backspace();
    selected_ = 0;
    return r;
}

void InputMethod::cancel() {
    if (Engine* e = engine()) e->cancel();
    selected_ = 0;
}

std::string InputMethod::choose(std::size_t index) {
    Engine* e = engine();
    if (!e) return {};
    std::string out = e->choose(index);
    selected_ = 0;
    return out;
}

std::string InputMethod::commit_raw() {
    Engine* e = engine();
    if (!e) return {};
    selected_ = 0;
    return e->commit_raw();
}

}  // namespace sporegram::ime
