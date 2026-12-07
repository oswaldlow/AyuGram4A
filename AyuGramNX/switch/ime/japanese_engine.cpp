// AyuGram NX — Japanese: rōmaji → kana → kanji.
//
// Typing builds hiragana incrementally (Hepburn and kunrei spellings both
// work, "nn"/"n'" for ん, doubled consonants for っ, "x"/"l" prefixes for the
// small kana). Conversion looks the kana up in SKK-JISYO.L:
//
//   1. the whole reading as an okuri-nasi entry       かんじ   → 漢字
//   2. the whole reading as stem + okurigana          おくる   → 送る
//   3. the longest prefix that has an entry, so a
//      phrase converts one word at a time            かんじを → 漢字 | を
//   4. the kana themselves, hiragana and katakana
//
// Choosing a prefix candidate commits it and leaves the rest of the reading
// composing, which is how a sentence is converted word by word.
//
// The dictionary is loaded on first use: ~5 MB of UTF-8 read from romfs and
// indexed in place, with no per-entry allocation for the text.

#include "input_method.hpp"
#include "utf8.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sporegram::ime {

std::string g_skk_dict = "romfs:/ime/SKK-JISYO.L.utf8";

namespace {

// ── Rōmaji ───────────────────────────────────────────────────────────────────

struct Kana {
    const char* romaji;
    const char* kana;
};

// Longest spellings are matched first, so "sha" wins over "sa".
constexpr Kana kRomaji[] = {
    // Vowels
    {"a", "あ"}, {"i", "い"}, {"u", "う"}, {"e", "え"}, {"o", "お"},
    // K / G
    {"ka", "か"}, {"ki", "き"}, {"ku", "く"}, {"ke", "け"}, {"ko", "こ"},
    {"kya", "きゃ"}, {"kyu", "きゅ"}, {"kyo", "きょ"}, {"kyi", "きぃ"}, {"kye", "きぇ"},
    {"ga", "が"}, {"gi", "ぎ"}, {"gu", "ぐ"}, {"ge", "げ"}, {"go", "ご"},
    {"gya", "ぎゃ"}, {"gyu", "ぎゅ"}, {"gyo", "ぎょ"}, {"gyi", "ぎぃ"}, {"gye", "ぎぇ"},
    {"ca", "か"}, {"cu", "く"}, {"co", "こ"}, {"qa", "くぁ"}, {"qi", "くぃ"},
    {"qe", "くぇ"}, {"qo", "くぉ"},
    // S / Z
    {"sa", "さ"}, {"si", "し"}, {"shi", "し"}, {"su", "す"}, {"se", "せ"}, {"so", "そ"},
    {"sha", "しゃ"}, {"shu", "しゅ"}, {"she", "しぇ"}, {"sho", "しょ"},
    {"sya", "しゃ"}, {"syu", "しゅ"}, {"sye", "しぇ"}, {"syo", "しょ"},
    {"za", "ざ"}, {"zi", "じ"}, {"ji", "じ"}, {"zu", "ず"}, {"ze", "ぜ"}, {"zo", "ぞ"},
    {"ja", "じゃ"}, {"ju", "じゅ"}, {"je", "じぇ"}, {"jo", "じょ"},
    {"jya", "じゃ"}, {"jyu", "じゅ"}, {"jye", "じぇ"}, {"jyo", "じょ"},
    {"zya", "じゃ"}, {"zyu", "じゅ"}, {"zye", "じぇ"}, {"zyo", "じょ"},
    // T / D
    {"ta", "た"}, {"ti", "ち"}, {"chi", "ち"}, {"tu", "つ"}, {"tsu", "つ"},
    {"te", "て"}, {"to", "と"},
    {"cha", "ちゃ"}, {"chu", "ちゅ"}, {"che", "ちぇ"}, {"cho", "ちょ"},
    {"tya", "ちゃ"}, {"tyu", "ちゅ"}, {"tye", "ちぇ"}, {"tyo", "ちょ"},
    {"cya", "ちゃ"}, {"cyu", "ちゅ"}, {"cye", "ちぇ"}, {"cyo", "ちょ"},
    {"tsa", "つぁ"}, {"tsi", "つぃ"}, {"tse", "つぇ"}, {"tso", "つぉ"},
    {"thi", "てぃ"}, {"thu", "てゅ"}, {"twu", "とぅ"},
    {"da", "だ"}, {"di", "ぢ"}, {"du", "づ"}, {"de", "で"}, {"do", "ど"},
    {"dya", "ぢゃ"}, {"dyu", "ぢゅ"}, {"dyo", "ぢょ"},
    {"dhi", "でぃ"}, {"dhu", "でゅ"}, {"dwu", "どぅ"},
    // N
    {"na", "な"}, {"ni", "に"}, {"nu", "ぬ"}, {"ne", "ね"}, {"no", "の"},
    {"nya", "にゃ"}, {"nyu", "にゅ"}, {"nyo", "にょ"}, {"nyi", "にぃ"}, {"nye", "にぇ"},
    {"nn", "ん"}, {"n'", "ん"}, {"xn", "ん"},
    // H / B / P / F
    {"ha", "は"}, {"hi", "ひ"}, {"hu", "ふ"}, {"fu", "ふ"}, {"he", "へ"}, {"ho", "ほ"},
    {"hya", "ひゃ"}, {"hyu", "ひゅ"}, {"hyo", "ひょ"}, {"hyi", "ひぃ"}, {"hye", "ひぇ"},
    {"fa", "ふぁ"}, {"fi", "ふぃ"}, {"fe", "ふぇ"}, {"fo", "ふぉ"},
    {"fya", "ふゃ"}, {"fyu", "ふゅ"}, {"fyo", "ふょ"},
    {"ba", "ば"}, {"bi", "び"}, {"bu", "ぶ"}, {"be", "べ"}, {"bo", "ぼ"},
    {"bya", "びゃ"}, {"byu", "びゅ"}, {"byo", "びょ"}, {"byi", "びぃ"}, {"bye", "びぇ"},
    {"pa", "ぱ"}, {"pi", "ぴ"}, {"pu", "ぷ"}, {"pe", "ぺ"}, {"po", "ぽ"},
    {"pya", "ぴゃ"}, {"pyu", "ぴゅ"}, {"pyo", "ぴょ"}, {"pyi", "ぴぃ"}, {"pye", "ぴぇ"},
    {"va", "ゔぁ"}, {"vi", "ゔぃ"}, {"vu", "ゔ"}, {"ve", "ゔぇ"}, {"vo", "ゔぉ"},
    // M
    {"ma", "ま"}, {"mi", "み"}, {"mu", "む"}, {"me", "め"}, {"mo", "も"},
    {"mya", "みゃ"}, {"myu", "みゅ"}, {"myo", "みょ"}, {"myi", "みぃ"}, {"mye", "みぇ"},
    // Y
    {"ya", "や"}, {"yu", "ゆ"}, {"yo", "よ"}, {"ye", "いぇ"},
    // R
    {"ra", "ら"}, {"ri", "り"}, {"ru", "る"}, {"re", "れ"}, {"ro", "ろ"},
    {"rya", "りゃ"}, {"ryu", "りゅ"}, {"ryo", "りょ"}, {"ryi", "りぃ"}, {"rye", "りぇ"},
    // W
    {"wa", "わ"}, {"wi", "うぃ"}, {"we", "うぇ"}, {"wo", "を"}, {"wyi", "ゐ"}, {"wye", "ゑ"},
    {"wha", "うぁ"}, {"whi", "うぃ"}, {"whe", "うぇ"}, {"who", "うぉ"},
    // Small kana
    {"xa", "ぁ"}, {"xi", "ぃ"}, {"xu", "ぅ"}, {"xe", "ぇ"}, {"xo", "ぉ"},
    {"la", "ぁ"}, {"li", "ぃ"}, {"lu", "ぅ"}, {"le", "ぇ"}, {"lo", "ぉ"},
    {"xya", "ゃ"}, {"xyu", "ゅ"}, {"xyo", "ょ"}, {"lya", "ゃ"}, {"lyu", "ゅ"}, {"lyo", "ょ"},
    {"xtu", "っ"}, {"ltu", "っ"}, {"xtsu", "っ"}, {"xwa", "ゎ"}, {"lwa", "ゎ"},
    {"xka", "ゕ"}, {"xke", "ゖ"},
    // Punctuation that belongs in a reading
    {"-", "ー"},
};

const std::unordered_map<std::string, std::string>& romaji_table() {
    static const std::unordered_map<std::string, std::string> table = [] {
        std::unordered_map<std::string, std::string> t;
        for (const Kana& k : kRomaji) t.emplace(k.romaji, k.kana);
        return t;
    }();
    return table;
}

// Whether `prefix` could still grow into a table entry.
bool romaji_prefix(const std::string& prefix) {
    for (const Kana& k : kRomaji) {
        if (std::strncmp(k.romaji, prefix.c_str(), prefix.size()) == 0 &&
            std::strlen(k.romaji) > prefix.size()) {
            return true;
        }
    }
    return false;
}

bool is_consonant(char c) {
    return c >= 'a' && c <= 'z' && std::strchr("aiueo", c) == nullptr;
}

// Hiragana → katakana is a fixed offset over the main block.
std::string to_katakana(const std::string& hiragana) {
    auto cps = utf8::decode(hiragana);
    for (auto& cp : cps) {
        if (cp >= 0x3041 && cp <= 0x3096) cp += 0x60;
    }
    return utf8::encode(cps);
}

// The rōmaji consonant SKK uses to key an okurigana: 送r for おくる.
char okuri_consonant(std::uint32_t kana) {
    struct Row { std::uint32_t from, to; char c; };
    static constexpr Row kRows[] = {
        {0x3042, 0x304A, 'a'},  // あ-お (vowels; only used for う/い verbs)
        {0x304B, 0x3054, 'k'},  // か-ご: か…こ k, が…ご g handled below
        {0x3055, 0x305E, 's'},  // さ-ぞ
        {0x305F, 0x3069, 't'},  // た-ど
        {0x306A, 0x306E, 'n'},  // な-の
        {0x306F, 0x307D, 'h'},  // は-ぽ
        {0x307E, 0x3082, 'm'},  // ま-も
        {0x3083, 0x3088, 'y'},  // ゃ-よ
        {0x3089, 0x308D, 'r'},  // ら-ろ
        {0x308E, 0x3092, 'w'},  // ゎ-を
    };
    if (kana == 0x3093) return 'n';  // ん
    if (kana == 0x3063) return 't';  // っ (送っ → 送t)
    for (const Row& row : kRows) {
        if (kana < row.from || kana > row.to) continue;
        const std::uint32_t at = kana - row.from;
        switch (row.c) {
            case 'a':
                // あいうえお: small ones and big ones alternate.
                return "aaiiuueeoo"[at];
            case 'k': return at % 2 == 0 ? 'k' : 'g';
            case 's': return at % 2 == 0 ? 's' : 'z';
            case 't':
                // た だ ち ぢ っ つ づ て で と ど
                return (at == 1 || at == 3 || at == 6 || at == 8 || at == 10) ? 'd' : 't';
            case 'h':
                // は ば ぱ ひ び ぴ …
                return at % 3 == 0 ? 'h' : (at % 3 == 1 ? 'b' : 'p');
            default: return row.c;
        }
    }
    return 0;
}

// ── SKK dictionary ──────────────────────────────────────────────────────────

class SkkDictionary {
   public:
    bool load(const std::string& path) {
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        std::fseek(f, 0, SEEK_END);
        const long size = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (size <= 0) { std::fclose(f); return false; }
        data_.resize(static_cast<std::size_t>(size));
        const std::size_t got = std::fread(data_.data(), 1, data_.size(), f);
        std::fclose(f);
        if (got != data_.size()) return false;

        bool okuri_ari = true;
        std::size_t line = 0;
        while (line < data_.size()) {
            std::size_t end = data_.find('\n', line);
            if (end == std::string::npos) end = data_.size();
            const std::string_view text(data_.data() + line, end - line);
            if (text.rfind(";; okuri-nasi", 0) == 0) okuri_ari = false;
            if (!text.empty() && text[0] != ';') {
                const std::size_t space = text.find(" /");
                if (space != std::string_view::npos) {
                    Entry e{text.substr(0, space), text.substr(space + 1)};
                    (okuri_ari ? ari_ : nasi_).push_back(e);
                }
            }
            line = end + 1;
        }
        const auto by_key = [](const Entry& a, const Entry& b) { return a.key < b.key; };
        std::sort(ari_.begin(), ari_.end(), by_key);
        std::sort(nasi_.begin(), nasi_.end(), by_key);
        return true;
    }

    std::vector<std::string> nasi(std::string_view reading) const {
        return lookup(nasi_, reading);
    }
    std::vector<std::string> ari(std::string_view key) const {
        return lookup(ari_, key);
    }

   private:
    struct Entry {
        std::string_view key;
        std::string_view candidates;  // "/漢字/幹事/"
    };

    static std::vector<std::string> lookup(const std::vector<Entry>& table,
                                           std::string_view key) {
        std::vector<std::string> out;
        const auto it = std::lower_bound(
            table.begin(), table.end(), key,
            [](const Entry& e, std::string_view k) { return e.key < k; });
        if (it == table.end() || it->key != key) return out;
        std::string_view rest = it->candidates;
        while (!rest.empty()) {
            if (rest.front() == '/') rest.remove_prefix(1);
            const std::size_t slash = rest.find('/');
            std::string_view word = rest.substr(0, slash);
            if (slash == std::string_view::npos) rest = {};
            else rest.remove_prefix(slash);
            // Annotations follow a ';'; entries written as Lisp — (concat …)
            // and the like — are SKK program code, not words.
            const std::size_t semi = word.find(';');
            if (semi != std::string_view::npos) word = word.substr(0, semi);
            if (word.empty() || word.front() == '[' || word.front() == ']' ||
                word.front() == '(') {
                continue;
            }
            out.emplace_back(word);
        }
        return out;
    }

    std::string data_;
    std::vector<Entry> ari_;
    std::vector<Entry> nasi_;
};

SkkDictionary& dictionary(bool& ok) {
    static SkkDictionary dict;
    static const bool loaded = dict.load(g_skk_dict);
    ok = loaded;
    return dict;
}

// ── Engine ──────────────────────────────────────────────────────────────────

class JapaneseEngine final : public Engine {
   public:
    JapaneseEngine() { (void)dictionary(ready_); }

    bool ready() const override { return ready_; }

    bool feed(char key) override {
        if (key >= 'A' && key <= 'Z') key = static_cast<char>(key - 'A' + 'a');
        const bool letter = key >= 'a' && key <= 'z';
        if (!letter && key != '-' && !(key == '\'' && pending_ == "n")) return false;
        pending_ += key;
        convert();
        rebuild();
        return true;
    }

    bool backspace() override {
        if (!pending_.empty()) {
            pending_.pop_back();
        } else if (!kana_.empty()) {
            kana_.pop_back();
        } else {
            return false;
        }
        rebuild();
        return true;
    }

    void cancel() override {
        kana_.clear();
        pending_.clear();
        rebuild();
    }

    bool composing() const override { return !kana_.empty() || !pending_.empty(); }

    std::string preedit() const override { return utf8::encode(kana_) + pending_; }

    const std::vector<std::string>& candidates() const override { return labels_; }

    std::string choose(std::size_t index) override {
        if (index >= candidates_.size()) return {};
        const Candidate chosen = candidates_[index];
        kana_.erase(kana_.begin(),
                    kana_.begin() + static_cast<long>(std::min(chosen.consumed, kana_.size())));
        std::string out = chosen.text;
        if (kana_.empty()) {
            // A trailing "n" or half-typed syllable goes out as typed.
            if (pending_ == "n") out += "ん";
            else out += pending_;
            pending_.clear();
        }
        rebuild();
        return out;
    }

    std::string commit_raw() override {
        std::string out = utf8::encode(kana_);
        out += pending_ == "n" ? std::string("ん") : pending_;
        cancel();
        return out;
    }

   private:
    struct Candidate {
        std::string text;
        std::size_t consumed;  // kana code points this candidate replaces
    };

    void append_kana(const std::string& kana) {
        for (const std::uint32_t cp : utf8::decode(kana)) kana_.push_back(cp);
    }

    // Moves whatever of `pending_` has become kana into `kana_`.
    void convert() {
        const auto& table = romaji_table();
        while (!pending_.empty()) {
            const auto exact = table.find(pending_);
            if (exact != table.end()) {
                append_kana(exact->second);
                pending_.clear();
                return;
            }
            if (romaji_prefix(pending_)) return;  // keep typing
            // Doubled consonant: っ, and the second letter starts over.
            if (pending_.size() >= 2 && pending_[0] == pending_[1] &&
                is_consonant(pending_[0]) && pending_[0] != 'n') {
                append_kana("っ");
                pending_.erase(0, 1);
                continue;
            }
            // "n" before a consonant other than y is ん.
            if (pending_.size() >= 2 && pending_[0] == 'n') {
                append_kana("ん");
                pending_.erase(0, 1);
                continue;
            }
            // Nothing can come of the first letter: keep it as typed.
            kana_.push_back(static_cast<unsigned char>(pending_[0]));
            pending_.erase(0, 1);
        }
    }

    void rebuild() {
        candidates_.clear();
        labels_.clear();
        if (kana_.empty()) {
            if (!pending_.empty()) candidates_.push_back({pending_, 0});
            for (const auto& c : candidates_) labels_.push_back(c.text);
            return;
        }
        const std::string reading = utf8::encode(kana_);
        bool ok = false;
        const SkkDictionary& dict = dictionary(ok);
        const auto add = [this](std::string text, std::size_t consumed) {
            for (const auto& c : candidates_) {
                if (c.text == text && c.consumed == consumed) return;
            }
            candidates_.push_back({std::move(text), consumed});
        };

        if (ok) {
            // 1. The whole reading.
            for (auto& w : dict.nasi(reading)) add(std::move(w), kana_.size());
            // 2. Stem + okurigana: the last kana is the okurigana, keyed by
            //    its consonant. A small っ before it belongs to the okurigana
            //    too (送った is 送 + った, keyed 送t).
            if (kana_.size() >= 2) {
                for (std::size_t tail = 1; tail <= 2 && tail < kana_.size(); ++tail) {
                    const std::size_t stem = kana_.size() - tail;
                    // Two kana of okurigana only when the first is っ
                    // (送った); other splits like お|くる are noise.
                    if (tail == 2 && kana_[stem] != 0x3063) continue;
                    const char c = okuri_consonant(kana_[stem]);
                    if (c == 0) continue;
                    std::string key = utf8::encode(kana_, 0, stem);
                    key += c;
                    const std::string okuri = utf8::encode(kana_, stem);
                    for (auto& w : dict.ari(key)) add(w + okuri, kana_.size());
                }
            }
            // 3. The longest prefix with an entry, for word-by-word
            //    conversion of a phrase.
            for (std::size_t n = kana_.size() - 1; n >= 1; --n) {
                const auto words = dict.nasi(utf8::encode(kana_, 0, n));
                if (words.empty()) continue;
                for (const auto& w : words) add(w, n);
                break;
            }
        }
        // 4. The kana themselves.
        add(reading, kana_.size());
        add(to_katakana(reading), kana_.size());
        // Put the kana first when nothing in the dictionary covers the whole
        // reading — a phrase still being typed should not jump to a prefix.
        if (!candidates_.empty() && candidates_.front().consumed != kana_.size()) {
            std::stable_partition(candidates_.begin(), candidates_.end(),
                                  [this](const Candidate& c) {
                                      return c.consumed == kana_.size();
                                  });
        }
        for (const auto& c : candidates_) labels_.push_back(c.text);
    }

    bool ready_ = false;
    std::vector<std::uint32_t> kana_;
    std::string pending_;
    std::vector<Candidate> candidates_;
    std::vector<std::string> labels_;
};

}  // namespace

std::unique_ptr<Engine> make_japanese_engine() {
    return std::make_unique<JapaneseEngine>();
}

}  // namespace sporegram::ime
