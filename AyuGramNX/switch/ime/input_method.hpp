// AyuGram NX — the input method behind the on-screen keyboard.
//
// The console's own keyboard (swkbd) is not used anywhere in this client. The
// on-screen keyboard is the composer's QWERTY grid, and this class turns the
// Latin keys it produces into Chinese or Japanese text:
//
//   Direct    letters go straight into the draft (English, and the Cyrillic
//             and symbol layouts the composer already had)
//   Pinyin    Simplified Chinese through Google Pinyin IME — the open-source
//             engine from the Android Open Source Project (Apache-2.0), as
//             carried by Qt Virtual Keyboard. Its sentence-level decoder
//             gives whole-phrase candidates, not one character at a time.
//   Japanese  rōmaji → kana as you type, then kana → kanji conversion from
//             the SKK-JISYO.L dictionary (GPL-2.0-or-later, skk-dev/dict),
//             with okurigana and longest-prefix segmentation.
//
// The class knows nothing about drawing or buttons. The composer feeds it key
// labels, asks it for the preedit and the candidate list, and inserts what it
// returns from choose()/commit_raw() into the draft.

#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace sporegram::ime {

enum class Mode {
    Direct,
    Pinyin,
    Japanese,
};

const char* mode_label(Mode mode);

class Engine {
   public:
    virtual ~Engine() = default;
    // One printable ASCII key. Returns false when the engine does not want
    // it (the composer then inserts the key itself).
    virtual bool feed(char key) = 0;
    virtual bool backspace() = 0;
    virtual void cancel() = 0;
    virtual bool composing() const = 0;
    virtual std::string preedit() const = 0;
    virtual const std::vector<std::string>& candidates() const = 0;
    // Commits candidate `index`. Returns the text to insert; may be empty if
    // the composition continues (a partial choice in a long sentence).
    virtual std::string choose(std::size_t index) = 0;
    // The composition as typed: kana for Japanese, letters for pinyin.
    virtual std::string commit_raw() = 0;
    // Whether the dictionary could be opened; shown when it cannot.
    virtual bool ready() const = 0;
};

class InputMethod {
   public:
    InputMethod();
    ~InputMethod();

    Mode mode() const { return mode_; }
    void set_mode(Mode mode);

    bool composing() const;
    std::string preedit() const;
    const std::vector<std::string>& candidates() const;
    std::size_t selected() const { return selected_; }
    // The page of candidates the bar shows, and moving through it.
    std::size_t page_size() const { return kPageSize; }
    std::size_t page_start() const { return (selected_ / kPageSize) * kPageSize; }
    void move_selection(int delta);
    bool ready() const;

    // Feeds a key label as the composer's grid produces it ("a", "Q", ",").
    // Returns true when the key was consumed by the composition. `commit`
    // receives any text that must go into the draft right now — punctuation
    // in a CJK mode, which also finishes the composition before it.
    bool feed(const std::string& key, std::string& commit);
    bool backspace();
    void cancel();
    std::string choose(std::size_t index);
    std::string choose_selected() { return choose(selected_); }
    std::string commit_raw();

   private:
    static constexpr std::size_t kPageSize = 8;
    Engine* engine() const;

    Mode mode_ = Mode::Direct;
    std::size_t selected_ = 0;
    std::unique_ptr<Engine> pinyin_;
    std::unique_ptr<Engine> japanese_;
};

// Engines, for tests and for the composer's factory.
std::unique_ptr<Engine> make_pinyin_engine();
std::unique_ptr<Engine> make_japanese_engine();

// Where the dictionaries are. romfs on the console; overridable for a host
// build.
void set_data_paths(const std::string& pinyin_dict, const std::string& pinyin_user,
                    const std::string& skk_dict);

}  // namespace sporegram::ime
