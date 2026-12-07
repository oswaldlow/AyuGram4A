// Sporegram — a log file on the SD card.
//
// A Switch has no console to print to, and a crash takes the screen with it. So
// anything worth knowing after the fact has to be on the card before it
// happens: the file is flushed and closed on every line, because a buffered
// last line is exactly the one a crash eats.
//
// Not a debugging convenience — the only evidence there is. Atmosphère writes
// its own report to sdmc:/atmosphere/crash_reports/ for an actual fault, but it
// says where the code died, not what it was doing.

#pragma once

#include <string>

namespace sporegram::log {

void open(const std::string& path);
void line(const std::string& text);
void close();

}  // namespace sporegram::log
