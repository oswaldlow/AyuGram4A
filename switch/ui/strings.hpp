// Sporegram — two languages, chosen at the call site.
//
// `tr("Написать", "Write")` rather than `tr(kWriteKey)` and a pair of tables.
// A key is a third thing to keep in step with the two translations, and the
// first time one of the three drifts the interface shows a key. Both strings
// in front of the reader means a wrong translation is a visible mistake in the
// line being read, not a lookup that silently misses.
//
// The cost is that the strings live in the binary twice, which for a few
// hundred short captions is a few kilobytes.
//
// `tr` returns a `const char*`, so it can fill the hint tables directly — they
// stop being `constexpr` and become ordinary locals, which costs an
// initialisation per frame and is invisible against the drawing.

#pragma once

namespace sporegram::ui {

enum class Lang { Ru, En };

void set_language(Lang language);
Lang language();

inline const char* tr(const char* ru, const char* en) {
    return language() == Lang::En ? en : ru;
}

}  // namespace sporegram::ui
