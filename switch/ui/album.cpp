#include "album.hpp"

#include "strings.hpp"

#include <switch.h>

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

#include <SDL2/SDL.h>

#include "draw.hpp"
#include "tg3ds/ui/image_decode.hpp"

namespace sporegram::ui::album {
namespace {

namespace d = sporegram::draw;

// Where the album can be. **Not one path.** On a console booting emuMMC the
// album is under the emuMMC image and `sdmc:/Nintendo/Album` holds nothing at
// all — which is exactly why an earlier build showed an empty grid. SSBot,
// written for this same machine, hardcodes `sdmc:/emuMMC/RAW1/Nintendo/Album/`
// and its own comment names the trap: "running on sysMMC while reading an
// emuMMC album".
//
// Every root that exists is walked, because a card can carry both.
constexpr const char* kRoots[] = {
    "sdmc:/Nintendo/Album",
    "sdmc:/emuMMC/RAW1/Nintendo/Album",
    "sdmc:/emuMMC/RAW2/Nintendo/Album",
    "sdmc:/emuMMC/RAW3/Nintendo/Album",
};

// Bounds. The album can hold tens of thousands of files; the grid shows a few
// dozen at a time and the uploader will never be asked for more than a handful,
// so a ceiling costs nothing and keeps the walk to well under a second.
constexpr std::size_t kMaxShots = 1024;
constexpr std::size_t kMaxGames = 64;

// The thumbnail cache. A cell is about 300 design units wide, so 256 is the right decode, and the
// grid shows four columns of four rows — sixteen cells plus a little slack.
// Eighteen slots at 256×256×4 is 4.7 MiB, which is why they are handed back
// the moment the screen closes: `TgsLoopCache` gives up its own frames under
// allocation pressure, so memory held by a screen nobody is looking at stops
// animated stickers in the conversation behind it.
constexpr int kThumbSide = 256;
constexpr std::size_t kThumbSlots = 18;

std::vector<Shot> g_shots;
std::vector<Game> g_games;
std::string g_note;
bool g_scanned = false;

struct Slot {
    std::string path;
    SDL_Texture* texture = nullptr;
    int width = 0;
    int height = 0;
    bool failed = false;
    std::uint32_t used = 0;
};

Slot g_slots[kThumbSlots];
std::uint32_t g_frame = 0;
bool g_decoded_this_frame = false;

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The game's identity as the console writes it: a 32-hex digest between the
// last dash and the extension. Not reversible — it is only a grouping key
// until capsa names it.
std::string game_key(const std::string& name) {
    const std::size_t dash = name.rfind('-');
    const std::size_t dot = name.rfind('.');
    if (dash == std::string::npos || dot == std::string::npos ||
        dot <= dash + 1) {
        return {};
    }
    std::string key = name.substr(dash + 1, dot - dash - 1);
    if (key.size() != 32) return {};
    for (char& c : key) {
        if (hex_value(c) < 0) return {};
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return key;
}

// The leading timestamp, packed into one comparable integer, in exactly the
// layout capsa uses for `CapsAlbumFileDateTime` — so the two can be compared
// without unpacking either.
std::uint64_t time_key(const std::string& name) {
    if (name.size() < 14) return 0;
    for (int i = 0; i < 14; ++i) {
        if (std::isdigit(static_cast<unsigned char>(name[i])) == 0) return 0;
    }
    const auto num = [&](int offset, int length) {
        int value = 0;
        for (int i = 0; i < length; ++i) {
            value = value * 10 + (name[offset + i] - '0');
        }
        return value;
    };
    const int year = num(0, 4);
    const int month = num(4, 2);
    const int day = num(6, 2);
    const int hour = num(8, 2);
    const int minute = num(10, 2);
    const int second = num(12, 2);
    if (month < 1 || month > 12 || day < 1 || day > 31) return 0;
    return (static_cast<std::uint64_t>(year) << 40) |
           (static_cast<std::uint64_t>(month) << 32) |
           (static_cast<std::uint64_t>(day) << 24) |
           (static_cast<std::uint64_t>(hour) << 16) |
           (static_cast<std::uint64_t>(minute) << 8) |
           static_cast<std::uint64_t>(second);
}

bool ends_with_ci(const std::string& value, const char* suffix) {
    const std::size_t n = std::strlen(suffix);
    if (value.size() < n) return false;
    for (std::size_t i = 0; i < n; ++i) {
        const char a = static_cast<char>(
            std::tolower(static_cast<unsigned char>(value[value.size() - n + i])));
        if (a != suffix[i]) return false;
    }
    return true;
}

void walk(const std::string& directory, int depth) {
    if (depth > 4 || g_shots.size() >= kMaxShots) return;
    DIR* handle = opendir(directory.c_str());
    if (handle == nullptr) return;

    while (struct dirent* entry = readdir(handle)) {
        if (g_shots.size() >= kMaxShots) break;
        if (entry->d_name[0] == '.') continue;
        const std::string name = entry->d_name;
        const std::string full = directory + "/" + name;

        // SSBot accepts png and bmp too; the Switch album writes jpg, but a
        // file put there by hand is still a file the user means to send.
        const bool image = ends_with_ci(name, ".jpg") ||
                           ends_with_ci(name, ".jpeg") ||
                           ends_with_ci(name, ".png");
        const bool video = ends_with_ci(name, ".mp4");
        if (image || video) {
            struct stat info {};
            if (stat(full.c_str(), &info) != 0) continue;
            Shot shot;
            shot.path = full;
            shot.name = name;
            shot.size = static_cast<std::int64_t>(info.st_size);
            shot.stamp = time_key(name);
            shot.video = video;
            g_shots.push_back(std::move(shot));
            continue;
        }

        struct stat info {};
        if (stat(full.c_str(), &info) == 0 && S_ISDIR(info.st_mode)) {
            walk(full, depth + 1);
        }
    }
    closedir(handle);
}

// capsa maps an album entry's timestamp to the application that made it; ns
// turns that id into the name the home menu shows. Both are optional: without
// them the groups keep a generic label, which is what the deck's "Все игры"
// row is anyway.
bool resolve_names() {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> stamps;
    bool album_answered = false;

    if (R_SUCCEEDED(capsaInitialize())) {
        for (int storage = 0; storage < 2; ++storage) {
            std::uint64_t total = 0;
            if (R_FAILED(capsaGetAlbumFileCount(
                    static_cast<CapsAlbumStorage>(storage), &total)) ||
                total == 0) {
                continue;
            }
            if (total > 8192) total = 8192;
            std::vector<CapsAlbumEntry> entries(total);
            std::uint64_t got = 0;
            if (R_FAILED(capsaGetAlbumFileList(
                    static_cast<CapsAlbumStorage>(storage), &got,
                    entries.data(), total))) {
                continue;
            }
            if (got > total) got = total;
            album_answered = album_answered || got > 0;
            for (std::uint64_t i = 0; i < got; ++i) {
                const CapsAlbumFileDateTime& when = entries[i].file_id.datetime;
                const std::uint64_t key =
                    (static_cast<std::uint64_t>(when.year) << 40) |
                    (static_cast<std::uint64_t>(when.month) << 32) |
                    (static_cast<std::uint64_t>(when.day) << 24) |
                    (static_cast<std::uint64_t>(when.hour) << 16) |
                    (static_cast<std::uint64_t>(when.minute) << 8) |
                    static_cast<std::uint64_t>(when.second);
                stamps.emplace_back(key, entries[i].file_id.application_id);
            }
        }
        capsaExit();
    }
    if (stamps.empty()) return false;
    std::sort(stamps.begin(), stamps.end());

    // One title id per group, taken from the first of its files that the album
    // database recognises.
    for (const Shot& shot : g_shots) {
        if (shot.game == 0 || shot.stamp == 0) continue;
        Game& game = g_games[shot.game];
        if (game.title_id != 0) continue;
        const auto at = std::lower_bound(
            stamps.begin(), stamps.end(),
            std::make_pair(shot.stamp, static_cast<std::uint64_t>(0)));
        if (at != stamps.end() && at->first == shot.stamp) {
            game.title_id = at->second;
        }
    }

    if (R_FAILED(nsInitialize())) return album_answered;
    // ~128 KiB. Far too large for the stack, as SSBot's own comment says.
    auto* control = static_cast<NsApplicationControlData*>(
        std::malloc(sizeof(NsApplicationControlData)));
    if (control != nullptr) {
        for (std::size_t i = 1; i < g_games.size(); ++i) {
            if (g_games[i].title_id == 0) continue;
            std::uint64_t out_size = 0;
            if (R_FAILED(nsGetApplicationControlData(
                    NsApplicationControlSource_Storage, g_games[i].title_id,
                    control, sizeof(NsApplicationControlData), &out_size))) {
                continue;
            }
            NacpLanguageEntry* entry = nullptr;
            if (R_FAILED(nacpGetLanguageEntry(&control->nacp, &entry)) ||
                entry == nullptr) {
                continue;
            }
            // NACP names are fixed-size and only NUL-terminated when short.
            const void* end = std::memchr(entry->name, 0, sizeof(entry->name));
            const std::size_t length =
                end != nullptr
                    ? static_cast<std::size_t>(static_cast<const char*>(end) -
                                               entry->name)
                    : sizeof(entry->name);
            if (length > 0) g_games[i].name.assign(entry->name, length);
        }
        std::free(control);
    }
    nsExit();
    return album_answered;
}

}  // namespace

bool scanned() { return g_scanned; }

void forget() {
    g_shots.clear();
    g_games.clear();
    g_note.clear();
    g_scanned = false;
}

bool scan() {
    forget();
    g_scanned = true;

    g_games.push_back({"", "Все игры", 0, 0});
    std::string walked;
    for (const char* root : kRoots) {
        const std::size_t before = g_shots.size();
        walk(root, 0);
        if (g_shots.size() != before) {
            if (!walked.empty()) walked += ", ";
            walked += root;
        }
    }

    if (g_shots.empty()) {
        // Naming every place that was looked in: an empty album and an album
        // in a place nobody looked are the same picture on screen.
        g_note = "Альбом пуст. Искал: ";
        for (std::size_t i = 0; i < sizeof(kRoots) / sizeof(kRoots[0]); ++i) {
            if (i != 0) g_note += ", ";
            g_note += kRoots[i];
        }
        return false;
    }

    // Newest first, which is the order the system album uses.
    std::sort(g_shots.begin(), g_shots.end(),
              [](const Shot& a, const Shot& b) { return a.stamp > b.stamp; });

    for (Shot& shot : g_shots) {
        const std::string key = game_key(shot.name);
        if (key.empty()) continue;
        std::size_t found = 0;
        for (std::size_t i = 1; i < g_games.size(); ++i) {
            if (g_games[i].key == key) {
                found = i;
                break;
            }
        }
        if (found == 0) {
            if (g_games.size() >= kMaxGames) continue;
            Game game;
            game.key = key;
            // Until capsa and ns answer, the digest's first characters are all
            // there is to tell two games apart by.
            game.name = std::string{tr("Игра ", "Game ")} + key.substr(0, 4);
            g_games.push_back(std::move(game));
            found = g_games.size() - 1;
        }
        shot.game = found;
        ++g_games[found].count;
    }
    g_games[0].count = g_shots.size();

    const bool named = resolve_names();

    // "Игры отсортированы по числу снимков — как в системном альбоме", frame
    // 03c. The "all" row stays first, so only the tail is sorted — and the
    // shots' group indices have to move with it.
    std::vector<std::size_t> order(g_games.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin() + 1, order.end(),
              [](std::size_t a, std::size_t b) {
                  return g_games[a].count > g_games[b].count;
              });
    std::vector<std::size_t> moved_to(g_games.size(), 0);
    std::vector<Game> sorted;
    sorted.reserve(g_games.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        moved_to[order[i]] = i;
        sorted.push_back(g_games[order[i]]);
    }
    g_games = std::move(sorted);
    for (Shot& shot : g_shots) shot.game = moved_to[shot.game];

    g_note = "Альбом: " + std::to_string(g_shots.size()) + " файлов, " +
             std::to_string(g_games.size() - 1) + " игр" +
             (named ? ", названия из системы" : ", названия недоступны") +
             " [" + walked + "]";
    return true;
}

const std::vector<Shot>& shots() { return g_shots; }
const std::vector<Game>& games() { return g_games; }
const std::string& note() { return g_note; }

void begin_frame() {
    ++g_frame;
    g_decoded_this_frame = false;
}

void release_textures() {
    for (Slot& slot : g_slots) {
        if (slot.texture != nullptr) SDL_DestroyTexture(slot.texture);
        slot.texture = nullptr;
        slot.path.clear();
        slot.failed = false;
        slot.used = 0;
    }
}

void shutdown() {
    for (Slot& slot : g_slots) {
        if (slot.texture != nullptr) SDL_DestroyTexture(slot.texture);
        slot.texture = nullptr;
        slot.path.clear();
    }
    forget();
}

bool draw_thumbnail(const Shot& shot, float x, float y, float width,
                    float height) {
    // A clip has no still frame on the card — the album keeps the video only —
    // so the grid draws it as a cell with a play mark, which the shell does.
    if (shot.video) return false;

    Slot* slot = nullptr;
    for (Slot& candidate : g_slots) {
        if (candidate.path == shot.path) {
            slot = &candidate;
            break;
        }
    }

    if (slot == nullptr) {
        if (g_decoded_this_frame) return false;
        // The least recently drawn slot, never one drawn this frame: a page
        // taller than the cache would otherwise evict itself.
        Slot* oldest = nullptr;
        for (Slot& candidate : g_slots) {
            if (candidate.used == g_frame) continue;
            if (oldest == nullptr || candidate.used < oldest->used) {
                oldest = &candidate;
            }
        }
        if (oldest == nullptr) return false;

        tg3ds::ui::DecodedImage image;
        static_assert(kThumbSide <= tg3ds::ui::kMaxScaledDimension,
                      "decode_image_file_scaled would refuse this outright");
        g_decoded_this_frame = true;
        if (!tg3ds::ui::decode_image_file_scaled(shot.path, kThumbSide,
                                                 image)) {
            oldest->path = shot.path;
            oldest->failed = true;
            oldest->used = g_frame;
            if (oldest->texture != nullptr) {
                SDL_DestroyTexture(oldest->texture);
                oldest->texture = nullptr;
            }
            return false;
        }

        SDL_Renderer* renderer = d::renderer();
        if (renderer == nullptr) return false;
        if (oldest->texture != nullptr) SDL_DestroyTexture(oldest->texture);
        oldest->texture = SDL_CreateTexture(
            renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC,
            image.texture_width, image.texture_height);
        if (oldest->texture == nullptr) return false;
        if (SDL_UpdateTexture(oldest->texture, nullptr, image.pixels.data(),
                              image.texture_width * 4) != 0) {
            SDL_DestroyTexture(oldest->texture);
            oldest->texture = nullptr;
            return false;
        }
        SDL_SetTextureBlendMode(oldest->texture, SDL_BLENDMODE_BLEND);
        oldest->path = shot.path;
        oldest->width = image.width;
        oldest->height = image.height;
        oldest->failed = false;
        slot = oldest;
    }

    slot->used = g_frame;
    if (slot->failed || slot->texture == nullptr) return false;

    // Fitted, aspect preserved, centred — and cropped to the decoded picture,
    // because it sits in the top-left of a power-of-two buffer.
    const float unit = d::scale();
    const float aspect = static_cast<float>(slot->width) /
                         static_cast<float>(std::max(1, slot->height));
    float drawn_w = width;
    float drawn_h = width / aspect;
    if (drawn_h > height) {
        drawn_h = height;
        drawn_w = height * aspect;
    }
    const SDL_FRect destination{(x + (width - drawn_w) / 2.0f) * unit,
                                (y + (height - drawn_h) / 2.0f) * unit,
                                drawn_w * unit, drawn_h * unit};
    const SDL_Rect crop{0, 0, slot->width, slot->height};
    return SDL_RenderCopyF(d::renderer(), slot->texture, &crop,
                           &destination) == 0;
}

}  // namespace sporegram::ui::album
