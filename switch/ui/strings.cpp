#include "strings.hpp"

namespace sporegram::ui {
namespace {

// Russian by default: this client was built for a Russian-speaking user and a
// first run before the setting is read should not be in a language they did
// not choose. The stored preference overrides it during startup.
Lang g_language = Lang::Ru;

}  // namespace

void set_language(Lang language) { g_language = language; }
Lang language() { return g_language; }

}  // namespace sporegram::ui
