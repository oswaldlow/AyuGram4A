// Sporegram — the console's own album, as a source of things to send.
//
// Frame 03c of the mockups: screenshots and clips, filtered by game, with the
// game's real name at the head of each group. Three facts make this its own
// module rather than a use of `app::upload::scan`:
//
//   1. The Switch album is `sdmc:/Nintendo/Album/YYYY/MM/DD/<file>`, four
//      levels down. `upload::scan` deliberately descends two, because a 3DS
//      camera folder is two deep.
//   2. A file's game is not in its path. It is the 32-hex digest at the end of
//      the name, and the digest is not reversible — the only way to a real
//      title is `capsa`, which maps an album entry's timestamp to an
//      application id, and then `ns` + NACP for the name.
//   3. The album holds thousands of files. The grid has to be bounded and
//      sorted before anything is drawn.
//
// The capsa/ns half follows SSBot (`/Volumes/Documents/SSBot-main`), the
// author's own code, which solved exactly this on this console.
//
// Everything here is best-effort: with no album services (or an emuMMC album
// read from sysMMC) the groups keep a generic label and the grid still works.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sporegram::ui::album {

struct Shot {
    std::string path;
    std::string name;
    std::int64_t size = 0;
    // Packed from the leading YYYYMMDDHHMMSS of the name: sorts the grid and
    // matches the file against the album entry that knows its title id.
    std::uint64_t stamp = 0;
    bool video = false;
    std::size_t game = 0;   // index into games(); 0 is "Все игры"
};

struct Game {
    std::string key;        // the 32-hex digest, or empty for the "all" row
    std::string name;
    std::uint64_t title_id = 0;
    std::size_t count = 0;
};

// Walks the album once and groups it. Returns false when the folder is not
// there at all, which on a console without a single screenshot is normal.
bool scan();
bool scanned();
void forget();

const std::vector<Shot>& shots();
const std::vector<Game>& games();

// How the scan went, in one line: how many files, how many games, whether the
// album services answered. Shown on the screen and written to the log, because
// an empty grid has three different causes and they look the same.
const std::string& note();

// Opens the frame for the thumbnail cache: releases what nothing asked for.
void begin_frame();

// Hands the thumbnail textures back. Called when the screen closes: they are
// several megabytes, and `TgsLoopCache` relinquishes its own frames under
// allocation pressure — so a closed screen still holding textures is enough to
// stop the animated stickers in the conversation behind it. The scan itself is
// kept: walking the card again would cost a second for nothing.
void release_textures();
void shutdown();

// Draws the shot's picture fitted in the box. False while it is still being
// decoded — one per frame, because a 1280×720 JPEG is tens of milliseconds.
bool draw_thumbnail(const Shot& shot, float x, float y, float width,
                    float height);

}  // namespace sporegram::ui::album
