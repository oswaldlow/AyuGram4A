#include "tg3ds/app/cache.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {
using tg3ds::app::cache::DialogCacheSnapshot;
void require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
void check(const DialogCacheSnapshot& s) {
    require(s.contacts.size() == 2 && s.histories.size() == 3, "lost peers");
    require(s.histories[1].size() == 1 && s.histories[1][0].id == 77 &&
            s.histories[1][0].text == "cached before upgrade", "lost history");
    require(s.read_inbox_max_ids == std::vector<std::int32_t>({11,77,19}) &&
            s.server_read_inbox_max_ids == std::vector<std::int32_t>({11,70,19}) &&
            s.read_outbox_max_ids == std::vector<std::int32_t>({9,68,17}),
            "lost read ledger");
    require(s.recent_pinned_peers.size() == 1 &&
            s.recent_pinned_peers[0].user_id == 1234 &&
            s.archived_pinned_peers.size() == 1 &&
            s.archived_pinned_peers[0].user_id == 1235 &&
            s.archived_dialog_peers.size() == 1, "lost folder/pin state");
    require(s.has_update_state && s.update_state.pts == 120 &&
            s.channel_update_states.size() == 1 &&
            s.channel_update_states[0].pts == 321, "lost sync cursors");
    require(s.forum_topics.empty() && s.forum_topic_histories.empty() &&
            s.histories[1][0].topic_id == 0, "invented topic state");
}
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    char directory[] = "/tmp/tg3ds-cache-v12.XXXXXX";
    if (!mkdtemp(directory)) return 2;
    const std::filesystem::path root(directory);
    try {
        const std::string path = (root / "dialogs").string();
        std::filesystem::copy_file(argv[1], path);
        std::string error;
        DialogCacheSnapshot s;
        require(tg3ds::app::cache::load_dialog_cache(path, 42, s, error),
                "v12 primary rejected: " + error);
        check(s);
        require(tg3ds::app::cache::save_dialog_cache(path, 42, s, error),
                "upgrade save failed: " + error);
        DialogCacheSnapshot upgraded;
        require(tg3ds::app::cache::load_dialog_cache(path, 42, upgraded, error),
                "upgraded primary rejected: " + error);
        check(upgraded);
        // A failed future write must still be recoverable from the retained
        // v12 generation after the first upgrade.
        { std::ofstream corrupt(path, std::ios::binary | std::ios::trunc);
          corrupt << "broken primary"; }
        DialogCacheSnapshot recovered;
        require(tg3ds::app::cache::load_dialog_cache(path, 42, recovered, error),
                "v12 backup recovery failed: " + error);
        check(recovered);
        DialogCacheSnapshot foreign;
        require(!tg3ds::app::cache::load_dialog_cache(path, 999, foreign, error),
                "foreign account accepted");
        std::filesystem::remove_all(root);
        std::cout << "PASS: v12 primary, upgrade, v12 backup recovery, account isolation\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        std::filesystem::remove_all(root);
        return 1;
    }
}
