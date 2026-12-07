// AyuGram NX — settings, filters and the message history store.

#include "ayu/ayu.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <regex>
#include <sstream>

namespace ayu {
namespace {

std::string g_config_path;

// Patterns compiled once per change of the list, not per message.
struct CompiledFilters {
    std::vector<std::string> source;
    bool case_insensitive = true;
    std::vector<std::regex> compiled;
};
CompiledFilters& compiled_filters() {
    static CompiledFilters filters;
    return filters;
}

bool parse_bool(const std::string& value) {
    return value == "1" || value == "true" || value == "on" || value == "yes";
}

// History records are one line each: tab-separated fields, with tab,
// newline and backslash escaped inside the text fields.
std::string escape(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (const char c : in) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '\t': out += "\\t"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            default: out += c;
        }
    }
    return out;
}

std::string unescape(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] != '\\' || i + 1 >= in.size()) { out += in[i]; continue; }
        const char n = in[++i];
        out += n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n;
    }
    return out;
}

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (true) {
        const std::size_t tab = line.find('\t', start);
        fields.push_back(line.substr(start, tab - start));
        if (tab == std::string::npos) break;
        start = tab + 1;
    }
    return fields;
}

void make_dirs(const std::string& path) {
    for (std::size_t i = 1; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/') {
            const std::string part = path.substr(0, i);
            if (!part.empty() && part.back() != ':') mkdir(part.c_str(), 0777);
        }
    }
}

bool same(const SavedMessage& m, std::int32_t type, std::int64_t peer) {
    return m.peer_type == type && m.peer_id == peer;
}

}  // namespace

Config& config() {
    static Config c;
    return c;
}

void load_config(const std::string& path) {
    g_config_path = path;
    std::ifstream in(path);
    if (!in) return;  // defaults; written on the first change
    Config& c = config();
    c.regex_filters.clear();
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string value = line.substr(eq + 1);
        if (key == "sendReadPackets") c.send_read_packets = parse_bool(value);
        else if (key == "sendOnlinePackets") c.send_online_packets = parse_bool(value);
        else if (key == "sendUploadProgress") c.send_typing_packets = parse_bool(value);
        else if (key == "markReadAfterSend") c.mark_read_after_send = parse_bool(value);
        else if (key == "saveDeletedMessages") c.save_deleted_messages = parse_bool(value);
        else if (key == "saveMessagesHistory") c.save_messages_history = parse_bool(value);
        else if (key == "regexFiltersEnabled") c.regex_filters_enabled = parse_bool(value);
        else if (key == "regexFiltersInChats") c.regex_filters_in_chats = parse_bool(value);
        else if (key == "regexFiltersCaseInsensitive")
            c.regex_filters_case_insensitive = parse_bool(value);
        else if (key == "deletedMark") c.deleted_mark = value;
        else if (key == "editedMark") c.edited_mark = value;
        else if (key == "filter" && check_pattern(value).empty())
            c.regex_filters.push_back(value);
    }
}

bool save_config() {
    if (g_config_path.empty()) return false;
    const std::size_t slash = g_config_path.rfind('/');
    if (slash != std::string::npos) make_dirs(g_config_path.substr(0, slash));
    std::ofstream out(g_config_path, std::ios::trunc);
    if (!out) return false;
    const Config& c = config();
    const auto b = [](bool v) { return v ? "1" : "0"; };
    out << "# AyuGram NX settings — the same names AyuGram4A uses.\n"
        << "sendReadPackets=" << b(c.send_read_packets) << '\n'
        << "sendOnlinePackets=" << b(c.send_online_packets) << '\n'
        << "sendUploadProgress=" << b(c.send_typing_packets) << '\n'
        << "markReadAfterSend=" << b(c.mark_read_after_send) << '\n'
        << "saveDeletedMessages=" << b(c.save_deleted_messages) << '\n'
        << "saveMessagesHistory=" << b(c.save_messages_history) << '\n'
        << "regexFiltersEnabled=" << b(c.regex_filters_enabled) << '\n'
        << "regexFiltersInChats=" << b(c.regex_filters_in_chats) << '\n'
        << "regexFiltersCaseInsensitive=" << b(c.regex_filters_case_insensitive) << '\n'
        << "deletedMark=" << c.deleted_mark << '\n'
        << "editedMark=" << c.edited_mark << '\n'
        << "# One line per filter: filter=<ECMAScript regular expression>\n";
    for (const std::string& f : c.regex_filters) out << "filter=" << f << '\n';
    return static_cast<bool>(out);
}

bool ghost_mode_active() {
    const Config& c = config();
    return !c.send_read_packets && !c.send_online_packets && !c.send_typing_packets;
}

void set_ghost_mode(bool enabled) {
    Config& c = config();
    c.send_read_packets = !enabled;
    c.send_online_packets = !enabled;
    c.send_typing_packets = !enabled;
    (void)save_config();
}

std::string check_pattern(const std::string& pattern) {
    if (pattern.empty()) return "empty pattern";
    try {
        std::regex test(pattern, std::regex::ECMAScript);
        (void)test;
    } catch (const std::regex_error& e) {
        return e.what();
    }
    return {};
}

bool filtered(const std::string& text, bool private_chat) {
    const Config& c = config();
    if (!c.regex_filters_enabled || c.regex_filters.empty() || text.empty()) return false;
    if (private_chat && !c.regex_filters_in_chats) return false;
    CompiledFilters& f = compiled_filters();
    if (f.source != c.regex_filters || f.case_insensitive != c.regex_filters_case_insensitive) {
        f.source = c.regex_filters;
        f.case_insensitive = c.regex_filters_case_insensitive;
        f.compiled.clear();
        auto flags = std::regex::ECMAScript | std::regex::optimize;
        if (f.case_insensitive) flags |= std::regex::icase;
        for (const std::string& pattern : f.source) {
            try {
                f.compiled.emplace_back(pattern, flags);
            } catch (const std::regex_error&) {
                // Validated on entry; a bad line edited into the file by hand
                // is skipped rather than taking the client down.
            }
        }
    }
    for (const std::regex& r : f.compiled) {
        if (std::regex_search(text, r)) return true;
    }
    return false;
}

// ── History ─────────────────────────────────────────────────────────────────

History& history() {
    static History h;
    return h;
}

void History::open(const std::string& directory, std::int64_t account_id) {
    if (account_id == account_id_ && directory == directory_) return;
    directory_ = directory;
    account_id_ = account_id;
    deleted_.clear();
    edits_.clear();
    if (account_id_ == 0) return;
    make_dirs(directory_);
    load(directory_ + "/" + std::to_string(account_id_) + ".deleted.tsv", deleted_);
    load(directory_ + "/" + std::to_string(account_id_) + ".edits.tsv", edits_);
}

void History::load(const std::string& file, std::vector<SavedMessage>& into) {
    std::ifstream in(file);
    std::string line;
    while (std::getline(in, line)) {
        const auto f = split_tabs(line);
        if (f.size() < 9) continue;
        SavedMessage m;
        m.peer_type = std::atoi(f[0].c_str());
        m.peer_id = std::atoll(f[1].c_str());
        m.id = std::atoi(f[2].c_str());
        m.date = std::atoi(f[3].c_str());
        m.recorded = std::atoi(f[4].c_str());
        m.outgoing = f[5] == "1";
        m.author = unescape(f[6]);
        m.text = unescape(f[7]);
        m.media = unescape(f[8]);
        into.push_back(std::move(m));
    }
}

void History::append(const std::string& file, const SavedMessage& m) {
    std::ofstream out(directory_ + "/" + std::to_string(account_id_) + file,
                      std::ios::app);
    out << m.peer_type << '\t' << m.peer_id << '\t' << m.id << '\t' << m.date << '\t'
        << m.recorded << '\t' << (m.outgoing ? 1 : 0) << '\t' << escape(m.author)
        << '\t' << escape(m.text) << '\t' << escape(m.media) << '\n';
}

void History::record_deleted(const SavedMessage& message) {
    if (!is_open() || !config().save_deleted_messages || message.id <= 0) return;
    if (was_deleted(message.peer_type, message.peer_id, message.id)) return;
    SavedMessage m = message;
    if (m.recorded == 0) m.recorded = static_cast<std::int32_t>(std::time(nullptr));
    deleted_.push_back(m);
    append(".deleted.tsv", m);
}

void History::record_edit(const SavedMessage& previous) {
    if (!is_open() || !config().save_messages_history || previous.id <= 0) return;
    // The same text twice is a reaction or a media refresh, not an edit.
    for (auto it = edits_.rbegin(); it != edits_.rend(); ++it) {
        if (it->id == previous.id && same(*it, previous.peer_type, previous.peer_id)) {
            if (it->text == previous.text && it->media == previous.media) return;
            break;
        }
    }
    SavedMessage m = previous;
    if (m.recorded == 0) m.recorded = static_cast<std::int32_t>(std::time(nullptr));
    edits_.push_back(m);
    append(".edits.tsv", m);
}

std::vector<SavedMessage> History::deleted_in(std::int32_t peer_type,
                                              std::int64_t peer_id) const {
    std::vector<SavedMessage> out;
    for (const auto& m : deleted_) {
        if (same(m, peer_type, peer_id)) out.push_back(m);
    }
    std::sort(out.begin(), out.end(),
              [](const SavedMessage& a, const SavedMessage& b) { return a.id < b.id; });
    return out;
}

std::vector<SavedMessage> History::edits_of(std::int32_t peer_type, std::int64_t peer_id,
                                            std::int32_t id) const {
    std::vector<SavedMessage> out;
    for (const auto& m : edits_) {
        if (m.id == id && same(m, peer_type, peer_id)) out.push_back(m);
    }
    return out;
}

std::size_t History::edit_count(std::int32_t peer_type, std::int64_t peer_id,
                                std::int32_t id) const {
    return static_cast<std::size_t>(std::count_if(
        edits_.begin(), edits_.end(), [&](const SavedMessage& m) {
            return m.id == id && same(m, peer_type, peer_id);
        }));
}

bool History::was_deleted(std::int32_t peer_type, std::int64_t peer_id,
                          std::int32_t id) const {
    return std::any_of(deleted_.begin(), deleted_.end(), [&](const SavedMessage& m) {
        return m.id == id && same(m, peer_type, peer_id);
    });
}

void History::clear() {
    deleted_.clear();
    edits_.clear();
    if (!is_open()) return;
    std::remove((directory_ + "/" + std::to_string(account_id_) + ".deleted.tsv").c_str());
    std::remove((directory_ + "/" + std::to_string(account_id_) + ".edits.tsv").c_str());
}

}  // namespace ayu
