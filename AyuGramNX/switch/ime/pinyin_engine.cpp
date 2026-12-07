// AyuGram NX — Simplified Chinese through Google Pinyin IME.
//
// The engine is a process-wide singleton (its functions are free functions
// over global state), so only one PinyinEngine may be live at a time — which
// is what InputMethod guarantees by owning exactly one.
//
// Decoding follows the Android PinyinIME's own loop: the letters typed so far
// are searched as a whole; candidate 0 is the best whole-sentence reading.
// Choosing a shorter candidate fixes those characters and the search resumes
// from the first unfixed syllable. When every syllable is fixed the engine
// reports a single candidate — the finished sentence — and that is committed.

#include "input_method.hpp"
#include "utf8.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "../../vendor/googlepinyin/include/pinyinime.h"

namespace sporegram::ime {

std::string g_pinyin_dict = "romfs:/ime/dict_pinyin.dat";
std::string g_pinyin_user = "sdmc:/switch/ayugram-nx/pinyin_user.dat";

namespace {

constexpr std::size_t kMaxCandidates = 64;
constexpr std::size_t kMaxSpelling = 40;  // letters, the engine's own bound

class PinyinEngine final : public Engine {
   public:
    PinyinEngine() {
        // Opening reads ~1 MB from romfs; done once, when the mode is first
        // picked, not at startup.
        ready_ = ime_pinyin::im_open_decoder(g_pinyin_dict.c_str(),
                                             g_pinyin_user.c_str());
        if (!ready_) {
            // A missing or unwritable user dictionary must not cost the
            // system one.
            ready_ = ime_pinyin::im_open_decoder(g_pinyin_dict.c_str(), nullptr);
        }
        if (ready_) ime_pinyin::im_set_max_lens(kMaxSpelling, kMaxSpelling / 2);
    }
    ~PinyinEngine() override {
        if (ready_) {
            ime_pinyin::im_flush_cache();
            ime_pinyin::im_close_decoder();
        }
    }

    bool ready() const override { return ready_; }

    bool feed(char key) override {
        if (key >= 'A' && key <= 'Z') key = static_cast<char>(key - 'A' + 'a');
        // An apostrophe separates syllables ("xi'an"), as on every pinyin IME.
        const bool letter = key >= 'a' && key <= 'z';
        if (!letter && !(key == '\'' && !spelling_.empty())) return false;
        if (!ready_) return false;
        if (spelling_.size() >= kMaxSpelling) return true;  // swallowed, full
        spelling_ += key;
        search();
        return true;
    }

    bool backspace() override {
        if (spelling_.empty()) return false;
        // A fixed choice is undone first — the same order as a phone IME, and
        // the only way back from a wrong partial pick.
        if (ime_pinyin::im_get_fixed_len() > 0) {
            count_ = ime_pinyin::im_cancel_last_choice();
            refresh();
            return true;
        }
        spelling_.pop_back();
        if (spelling_.empty()) {
            cancel();
        } else {
            search();
        }
        return true;
    }

    void cancel() override {
        spelling_.clear();
        candidates_.clear();
        count_ = 0;
        if (ready_) ime_pinyin::im_reset_search();
    }

    bool composing() const override { return !spelling_.empty(); }

    std::string preedit() const override { return preedit_; }

    const std::vector<std::string>& candidates() const override {
        return candidates_;
    }

    std::string choose(std::size_t index) override {
        if (!ready_ || index >= candidates_.size()) return {};
        count_ = ime_pinyin::im_choose(index);
        const std::uint16_t* starts = nullptr;
        const std::size_t syllables = ime_pinyin::im_get_spl_start_pos(starts);
        const std::size_t fixed = ime_pinyin::im_get_fixed_len();
        if (fixed >= syllables) {
            // Finished: the one remaining candidate is the whole sentence.
            ime_pinyin::char16 buffer[kMaxSpelling + 2] = {};
            std::string result;
            if (ime_pinyin::im_get_candidate(0, buffer, kMaxSpelling + 1)) {
                result = utf8::from_utf16(buffer);
            }
            // Letters the decoder could not parse (a stray "v", say) are kept
            // rather than silently dropped.
            std::size_t decoded = 0;
            const char* sps = ime_pinyin::im_get_sps_str(&decoded);
            if (sps && decoded < spelling_.size()) {
                result += spelling_.substr(decoded);
            }
            cancel();
            return result;
        }
        refresh();
        return {};
    }

    std::string commit_raw() override {
        std::string raw = spelling_;
        raw.erase(std::remove(raw.begin(), raw.end(), '\''), raw.end());
        cancel();
        return raw;
    }

   private:
    void search() {
        ime_pinyin::im_reset_search();
        count_ = ime_pinyin::im_search(spelling_.c_str(), spelling_.size());
        refresh();
    }

    void refresh() {
        candidates_.clear();
        const std::size_t limit = std::min(count_, kMaxCandidates);
        ime_pinyin::char16 buffer[kMaxSpelling + 2];
        for (std::size_t i = 0; i < limit; ++i) {
            std::fill(std::begin(buffer), std::end(buffer), 0);
            if (!ime_pinyin::im_get_candidate(i, buffer, kMaxSpelling + 1)) break;
            std::string text = utf8::from_utf16(buffer);
            if (!text.empty()) candidates_.push_back(std::move(text));
        }

        // Preedit: the fixed characters, then the unfixed syllables of the
        // spelling separated by apostrophes, as the engine segmented them.
        preedit_.clear();
        const std::size_t fixed = ime_pinyin::im_get_fixed_len();
        if (fixed > 0 && !candidates_.empty()) {
            ime_pinyin::char16 full[kMaxSpelling + 2] = {};
            if (ime_pinyin::im_get_candidate(0, full, kMaxSpelling + 1)) {
                const auto cps = utf8::decode(utf8::from_utf16(full));
                preedit_ = utf8::encode(cps, 0, fixed);
            }
        }
        std::size_t decoded = 0;
        const char* sps = ime_pinyin::im_get_sps_str(&decoded);
        const std::uint16_t* starts = nullptr;
        const std::size_t syllables = ime_pinyin::im_get_spl_start_pos(starts);
        if (sps && starts && syllables > 0) {
            for (std::size_t s = fixed; s < syllables; ++s) {
                if (s > fixed) preedit_ += '\'';
                preedit_.append(sps + starts[s], sps + starts[s + 1]);
            }
            if (decoded < spelling_.size()) preedit_ += spelling_.substr(decoded);
        } else {
            preedit_ += spelling_;
        }
    }

    bool ready_ = false;
    std::string spelling_;
    std::string preedit_;
    std::vector<std::string> candidates_;
    std::size_t count_ = 0;
};

}  // namespace

std::unique_ptr<Engine> make_pinyin_engine() {
    return std::make_unique<PinyinEngine>();
}

}  // namespace sporegram::ime
