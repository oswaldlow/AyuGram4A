#include "tg3ds/app/cache.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

namespace {
namespace cache = tg3ds::app::cache;
namespace fs = std::filesystem;
using Snapshot = cache::DialogCacheSnapshot;
void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
int operations = 0, writes = 0, stop_before = 0, fail_before = 0;
bool fat_rename = false, deny_renames = false;
bool hook(const char* op, const char*, const char* target) {
    ++operations;
    if (stop_before == operations) _exit(90);
    if (std::string(op) == "write") ++writes;
    if (fail_before == operations) return false;
    return std::string(op) != "rename" ||
           (!deny_renames && !(fat_rename && fs::exists(target)));
}
void install_hook(bool fat = false, int stop = 0, int fail = 0) {
    operations = writes = 0;
    stop_before = stop;
    fail_before = fail;
    fat_rename = fat;
    deny_renames = false;
    cache::set_file_operation_hook(hook);
}
void no_hook() { cache::set_file_operation_hook(nullptr); }
Snapshot generation(Snapshot seed, int n) {
    auto& message = seed.histories[1][0];
    message.id = 100 + n;
    message.text = "generation " + std::to_string(n);
    seed.read_inbox_max_ids[1] = 105 + n;
    seed.server_read_inbox_max_ids[1] = 100 + n;
    seed.read_outbox_max_ids[1] = 90 + n;
    seed.update_state.pts = 120 + n;
    seed.channel_update_states[0].pts = 321 + n;
    return seed;
}
bool save(const std::string& path, const Snapshot& value) {
    std::string error;
    return cache::save_dialog_cache(path, 42, value, error);
}
void check(const std::string& path, int n) {
    Snapshot s;
    std::string error;
    require(cache::load_dialog_cache(path, 42, s, error), "load: " + error);
    require(s.histories[1][0].id == 100 + n &&
            s.histories[1][0].text == "generation " + std::to_string(n) &&
            s.read_inbox_max_ids[1] == 105 + n &&
            s.server_read_inbox_max_ids[1] == 100 + n &&
            s.read_outbox_max_ids[1] == 90 + n &&
            s.update_state.pts == 120 + n &&
            s.channel_update_states[0].pts == 321 + n,
            "message, read ledger and sync cursors must share a generation");
}
void corrupt(const std::string& path) { std::ofstream(path) << "torn write"; }
void seed_path(const std::string& path, const Snapshot& seed) {
    no_hook();
    require(save(path, generation(seed, 1)), "seed 1");
    require(save(path, generation(seed, 2)), "seed 2");
}
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    char directory[] = "/tmp/tg3ds-cache-commit.XXXXXX";
    if (!mkdtemp(directory)) return 2;
    const fs::path root(directory);
    try {
        Snapshot seed;
        std::string error;
        require(cache::load_dialog_cache(argv[1], 42, seed, error), "fixture");
        const auto fresh = [&](const std::string& name) {
            fs::create_directory(root / name);
            const std::string path = (root / name / "dialogs").string();
            seed_path(path, seed);
            return path;
        };
        for (const bool fat : {false, true}) {
            const auto path = fresh(fat ? "fat" : "posix");
            install_hook(fat);
            require(save(path, generation(seed, 3)), "normal commit");
            const int operation_count = operations;
            require(writes == 1, "changed snapshot must write only one full file");
            no_hook();
            check(path, 3);
            check(path + ".bak", 2);
            install_hook(fat);
            require(save(path, generation(seed, 3)), "identical commit");
            require(operations == 0, "identical snapshot must not mutate files");
            no_hook();
            check(path + ".bak", 2);  // No-op retains older recovery generation.

            // Abrupt process exit before every write/rename boundary, then
            // after the final commit. Recovery must never mix rows/cursors.
            for (int stop = 1; stop <= operation_count + 1; ++stop) {
                const auto crash = fresh("crash-" + std::to_string(fat) +
                                         "-" + std::to_string(stop));
                const pid_t child = fork();
                require(child >= 0, "fork");
                if (child == 0) {
                    install_hook(fat, stop);
                    const bool saved = save(crash, generation(seed, 3));
                    _exit(saved ? 91 : 92);
                }
                int status = 0;
                require(waitpid(child, &status, 0) == child && WIFEXITED(status),
                        "child exited abnormally");
                require(WEXITSTATUS(status) == 90 || WEXITSTATUS(status) == 91,
                        "unexpected commit failure");
                check(crash, WEXITSTATUS(status) == 91 ? 3 : 2);
            }
            for (int fail = 1; fail <= operation_count; ++fail) {
                const auto failed = fresh("fail-" + std::to_string(fat) +
                                          "-" + std::to_string(fail));
                install_hook(fat, 0, fail);
                const bool saved = save(failed, generation(seed, 3));
                no_hook();
                check(failed, saved ? 3 : 2);
            }
        }
        const auto denied = fresh("deny-renames");
        install_hook();
        deny_renames = true;
        require(!save(denied, generation(seed, 3)), "rename denial must fail");
        no_hook();
        check(denied, 2);  // Failed rotation must not delete the source primary.

        const auto repair = fresh("repair-backup");
        for (const bool missing : {true, false}) {
            if (missing) fs::remove(repair + ".bak");
            else corrupt(repair + ".bak");
            require(save(repair, generation(seed, 2)), "repair identical backup");
            check(repair + ".bak", 2);
        }
        const auto damaged = fresh("damaged-primary");
        corrupt(damaged);
        require(save(damaged, generation(seed, 3)), "replace damaged primary");
        check(damaged + ".bak", 1);
        corrupt(damaged);
        check(damaged, 1);

        const auto foreign = fresh("foreign-primary");
        require(cache::save_dialog_cache((root / "foreign").string(), 999,
                                         generation(seed, 8), error), "foreign seed");
        fs::copy_file(root / "foreign", foreign, fs::copy_options::overwrite_existing);
        require(save(foreign, generation(seed, 3)), "replace foreign primary");
        check(foreign + ".bak", 1);
        fs::remove_all(root);
        std::cout << "PASS: single-write rotation, no-op/repair, POSIX/FAT crash boundaries, I/O failures, cursor/ledger atomicity, account isolation\n";
    } catch (const std::exception& e) {
        no_hook();
        std::cerr << "FAIL: " << e.what() << '\n';
        fs::remove_all(root);
        return 1;
    }
}
