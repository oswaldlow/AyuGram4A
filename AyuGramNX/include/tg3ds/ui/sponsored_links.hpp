#pragma once
#include <algorithm>
#include <cctype>
#include <string>

namespace tg3ds::ui {
// Exact host boundaries matter: t.me.evil.test and telegram.org@evil.test
// must use the external-link confirmation just like any other outside site.
inline bool sponsored_link_needs_confirmation(const std::string& url) {
    std::string s = url;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (s.find_first_of("\\\r\n\t ") != std::string::npos) return true;
    const auto scheme = s.find("://");
    if (scheme == std::string::npos || (s.substr(0, scheme) != "https" && s.substr(0, scheme) != "http"))
        return true;
    const auto start = scheme + 3, end = s.find_first_of("/?#", start);
    const auto host = s.substr(start, end == std::string::npos ? end : end-start);
    if (host.empty() || host.find_first_of("@:%") != std::string::npos) return true;
    for (const char* value : {"telegram.org", "telegram.me", "telegram.dog", "t.me", "telegra.ph", "te.legra.ph", "graph.org", "fragment.com", "telesco.pe"}) {
        const std::string trusted(value);
        if (host == trusted || (host.size() > trusted.size() &&
            host.compare(host.size()-trusted.size(), trusted.size(), trusted) == 0 &&
            host[host.size()-trusted.size()-1] == '.')) return false;
    }
    return true;
}
}
