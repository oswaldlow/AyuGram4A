// AyuGram NX — host test for the on-screen keyboard's input methods.
//
// Runs the real engines (Google Pinyin and the SKK-based Japanese converter)
// on a PC against the same dictionaries the console loads from romfs, so a
// broken dictionary or a regression in conversion is caught in CI before it
// reaches a Switch.
//
//   g++ -std=gnu++17 -I switch -I vendor/googlepinyin/compat ...

#include <cstdio>
#include <string>
#include <vector>

#include "ime/input_method.hpp"

namespace ime = sporegram::ime;

static int failures = 0;

static void expect(bool ok, const std::string& what) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) ++failures;
}

static std::string type(ime::InputMethod& im, const std::string& keys) {
    std::string committed;
    for (const char c : keys) {
        std::string out;
        if (!im.feed(std::string(1, c), out)) committed += c;
        committed += out;
    }
    return committed;
}

static bool has(const std::vector<std::string>& list, const std::string& word,
                std::size_t within = 10) {
    for (std::size_t i = 0; i < list.size() && i < within; ++i) {
        if (list[i] == word) return true;
    }
    return false;
}

static std::string join(const std::vector<std::string>& list, std::size_t n = 8) {
    std::string out;
    for (std::size_t i = 0; i < list.size() && i < n; ++i) out += list[i] + " ";
    return out;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s dict_pinyin.dat SKK-JISYO.L.utf8\n", argv[0]);
        return 2;
    }
    ime::set_data_paths(argv[1], "", argv[2]);

    // ── Pinyin ──────────────────────────────────────────────────────────────
    {
        ime::InputMethod im;
        im.set_mode(ime::Mode::Pinyin);
        expect(im.ready(), "pinyin dictionary opens");
        type(im, "nihao");
        std::printf("      nihao -> %s| preedit %s\n", join(im.candidates()).c_str(),
                    im.preedit().c_str());
        expect(has(im.candidates(), "你好"), "nihao offers 你好");
        const std::string out = im.choose(0);
        expect(out == "你好", "choosing the sentence commits 你好 (got " + out + ")");
        expect(!im.composing(), "composition ends after commit");

        type(im, "zhongguoren");
        std::printf("      zhongguoren -> %s\n", join(im.candidates()).c_str());
        expect(has(im.candidates(), "中国人", 3), "zhongguoren offers 中国人");
        im.cancel();

        // A partial choice keeps composing the rest.
        type(im, "woaini");
        std::string total;
        for (int guard = 0; guard < 8 && im.composing(); ++guard) {
            const auto& c = im.candidates();
            std::size_t pick = c.size() > 1 ? 1 : 0;
            total += im.choose(pick);
        }
        std::printf("      woaini via partial picks -> %s\n", total.c_str());
        expect(!total.empty() && !im.composing(), "partial choices finish");

        std::string punct;
        type(im, "hao");
        im.feed(",", punct);
        expect(punct.find("，") != std::string::npos, "comma commits with full-width ，");
    }

    // ── Japanese ────────────────────────────────────────────────────────────
    {
        ime::InputMethod im;
        im.set_mode(ime::Mode::Japanese);
        expect(im.ready(), "SKK dictionary loads");

        type(im, "kanji");
        std::printf("      kanji -> %s| preedit %s\n", join(im.candidates()).c_str(),
                    im.preedit().c_str());
        expect(im.preedit() == "かんじ", "kanji types かんじ");
        expect(has(im.candidates(), "漢字"), "かんじ offers 漢字");
        im.cancel();

        type(im, "nihongo");
        expect(has(im.candidates(), "日本語"), "にほんご offers 日本語");
        im.cancel();

        type(im, "okuru");
        std::printf("      okuru -> %s\n", join(im.candidates()).c_str());
        expect(has(im.candidates(), "送る"), "おくる offers 送る (okurigana)");
        im.cancel();

        type(im, "okutta");
        std::printf("      okutta -> %s\n", join(im.candidates()).c_str());
        expect(has(im.candidates(), "送った"), "おくった offers 送った (っ okurigana)");
        im.cancel();

        type(im, "kitte");
        expect(im.preedit() == "きって", "kitte types きって (っ)");
        im.cancel();

        type(im, "konnnichiha");
        expect(im.preedit() == "こんにちは", "konnnichiha types こんにちは");
        im.cancel();

        // Word-by-word: a prefix candidate leaves the rest composing.
        type(im, "kanjiwo");
        std::size_t prefix = im.candidates().size();
        for (std::size_t i = 0; i < im.candidates().size(); ++i) {
            if (im.candidates()[i] == "漢字") { prefix = i; break; }
        }
        expect(prefix < im.candidates().size(), "かんじを offers the prefix 漢字");
        if (prefix < im.candidates().size()) {
            const std::string first = im.choose(prefix);
            expect(first == "漢字" && im.preedit() == "を",
                   "choosing 漢字 leaves を composing (got " + first + " | " +
                       im.preedit() + ")");
        }
        im.cancel();

        type(im, "aiueo");
        expect(has(im.candidates(), "アイウエオ", 20), "katakana is always offered");
        im.cancel();
    }

    std::printf("\n%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
