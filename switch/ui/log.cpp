// Sporegram — a log file on the SD card.

#include "log.hpp"

#include <switch.h>

#include <cstdio>

namespace sporegram::log {
namespace {
std::string g_path;
}  // namespace

void open(const std::string& path) {
    g_path = path;
    // Truncate: a log that grows across runs makes the interesting run harder
    // to find, and the last run is the one being asked about.
    if (std::FILE* file = std::fopen(g_path.c_str(), "w")) {
        std::fputs("--- sporegram ---\n", file);
        std::fclose(file);
    }
}

void line(const std::string& text) {
    if (g_path.empty()) return;
    // Opened, written, flushed and closed per line. Slow, and deliberately so:
    // the line worth reading is the one written immediately before the fault,
    // and a buffered stream loses exactly that one.
    if (std::FILE* file = std::fopen(g_path.c_str(), "a")) {
        std::fprintf(file, "[%8.3f] %s\n",
                     static_cast<double>(armTicksToNs(armGetSystemTick())) / 1e9,
                     text.c_str());
        std::fflush(file);
        std::fclose(file);
    }
}

void close() { g_path.clear(); }

}  // namespace sporegram::log
