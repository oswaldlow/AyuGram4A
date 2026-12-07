#include "tg3ds/app/cache.hpp"
#include "tg3ds/mtproto/crypto.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <unistd.h>

using namespace tg3ds;
namespace cache = tg3ds::app::cache;
using Snapshot = cache::DialogCacheSnapshot;
static std::vector<unsigned char> bytes(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}
static void verify(const mtproto::ApiMessage& message) {
    assert(message.silent && message.entities[0].collapsed);
    const auto& p = message.poll;
    assert(p.id == 101 && p.question == "Question?" && p.total_voters == 19);
    assert(p.closed && p.multiple_choice && p.quiz && p.public_voters && p.revoting_disabled);
    assert(p.results_min && p.has_results && p.has_total_voters && p.truncated);
    assert(p.options.size() == 2 && p.options[0].text == "First");
    assert(p.options[0].option == std::vector<std::uint8_t>({0, 255, 4}));
    assert(p.options[0].voters == 17 && p.options[0].chosen && p.options[0].correct && p.options[0].has_voters);
    assert(p.options[1].voters == 2 && !p.options[1].chosen);
    assert(message.contact.present && message.contact.phone_number == "+123456");
    assert(message.contact.first_name == "Name" && message.contact.last_name == "Surname" && message.contact.user_id == 123);
    assert(message.location.present && message.location.live && message.location.latitude == 36.25 && message.location.longitude == 29.41);
    assert(message.location.title == "Title" && message.location.address == "Address" && message.location.period == 900);
    const auto& r = message.reply_markup;
    assert(r.kind == ReplyMarkupKind::Inline && r.rows.size() == 2 && r.placeholder == "Input");
    assert(r.single_use && r.selective && r.persistent && r.truncated);
    for (int i = 0; i < 12; ++i) {
        const auto& b = r.rows[i / 6].buttons[i % 6];
        assert(static_cast<int>(b.kind) == i && b.text == "Button" && b.url == "https://example.org");
        assert(b.value == "Value" && b.user_id == 123 && b.requires_password);
        assert(b.data == std::vector<std::uint8_t>({0, 1, 255}));
    }
}
int main(int argc, char** argv) {
    assert(argc == 3);
    char temporary[] = "/tmp/tg3ds-payload-cache.XXXXXX";
    assert(mkdtemp(temporary));
    const std::string path = std::string(temporary) + "/dialogs";
    std::string error;
    Snapshot seed;
    for (int version = 13; version <= 14; ++version) {
        assert(cache::load_dialog_cache(argv[version - 12], 42, seed, error));
        assert(seed.contacts.size() == 1 && seed.forum_topics.size() == 1 && seed.forum_topic_histories.size() == 1);
        const auto& history = seed.forum_topic_histories[0];
        assert(history.messages.size() == 1 && history.messages[0].text == "legacy quote");
        assert(history.local_read_inbox_max_id == (version == 13 ? 27 : 29) && history.server_read_inbox_max_id == 27);
        assert(history.read_outbox_max_id == 30 && !history.messages[0].entities[0].collapsed);
        assert(!history.messages[0].silent && history.messages[0].poll.id == 0 && history.messages[0].reply_markup.rows.empty());
        assert(!seed.users_notify_settings.known && seed.peer_notify_settings.empty() && !seed.forum_topics[0].topics[0].notify_settings.known);
        assert(cache::save_dialog_cache(path, 42, seed, error));
        Snapshot upgraded; assert(cache::load_dialog_cache(path, 42, upgraded, error));
        assert(upgraded.forum_topic_histories[0].local_read_inbox_max_id == history.local_read_inbox_max_id);
    }
    auto& message = seed.forum_topic_histories[0].messages[0];
    message.silent = true; message.entities[0].collapsed = true;
    message.poll = {101, "Question?", {{"First", {0,255,4}, 17, true, true, true}, {"Second", {7}, 2}}, 19,
                    true, true, true, true, true, true, true, true, true};
    message.contact = {true, "+123456", "Name", "Surname", 123};
    message.location = {true, 36.25, 29.41, "Title", "Address", true, 900};
    auto& markup = message.reply_markup;
    markup.kind = ReplyMarkupKind::Inline; markup.placeholder = "Input";
    markup.single_use = markup.selective = markup.persistent = markup.truncated = true;
    markup.rows.resize(2);
    for (int i = 0; i < 12; ++i) markup.rows[i / 6].buttons.push_back(
        {static_cast<BotButtonKind>(i), "Button", "https://example.org", {0,1,255}, "Value", 123, true});
    seed.dialog_previews[1] = message;
    seed.forum_topics[0].topics[0].preview = message;
    seed.histories[0] = {message};
    seed.users_notify_settings = {true, true, 0};
    seed.chats_notify_settings = {true, false, 0};
    seed.broadcasts_notify_settings = {true, true, 2147483647};
    seed.peer_notify_settings = {{seed.contacts[0].peer, {true, true, 1800000000}}};
    seed.forum_topics[0].topics[0].notify_settings = {true, true, 1900000000};
    assert(cache::save_dialog_cache(path, 42, seed, error));
    Snapshot restored; assert(cache::load_dialog_cache(path, 42, restored, error));
    verify(restored.forum_topic_histories[0].messages[0]); verify(restored.histories[0][0]);
    verify(restored.dialog_previews[1]); verify(restored.forum_topics[0].topics[0].preview);
    assert(restored.users_notify_settings.known && restored.users_notify_settings.has_mute_until && restored.users_notify_settings.mute_until == 0);
    assert(restored.chats_notify_settings.known && !restored.chats_notify_settings.has_mute_until);
    assert(restored.broadcasts_notify_settings.mute_until == 2147483647);
    assert(restored.peer_notify_settings.size() == 1 && restored.peer_notify_settings[0].settings.mute_until == 1800000000);
    assert(restored.forum_topics[0].topics[0].notify_settings.mute_until == 1900000000);
    const auto durable = bytes(path);
    const auto rejected = [&](auto mutation) {
        auto invalid = seed; mutation(invalid); assert(!cache::save_dialog_cache(path, 42, invalid, error)); assert(bytes(path) == durable);
    };
    rejected([](Snapshot& s){s.histories[0][0].poll.question.assign(4097, 'q');});
    rejected([](Snapshot& s){s.histories[0][0].poll.options.resize(33);});
    rejected([](Snapshot& s){s.histories[0][0].poll.options[0].option.resize(101);});
    rejected([](Snapshot& s){s.histories[0][0].poll.total_voters = -1;});
    rejected([](Snapshot& s){s.histories[0][0].contact.phone_number.assign(129, '1');});
    rejected([](Snapshot& s){s.histories[0][0].location.latitude = std::numeric_limits<double>::quiet_NaN();});
    rejected([](Snapshot& s){s.histories[0][0].location.longitude = 181;});
    rejected([](Snapshot& s){s.histories[0][0].reply_markup.rows.resize(17);});
    rejected([](Snapshot& s){s.histories[0][0].reply_markup.rows[0].buttons[0].data.resize(65);});
    rejected([](Snapshot& s){s.histories[0][0].entities[0].kind = mtproto::ApiTextEntityKind::Bold;});
    rejected([](Snapshot& s){s.users_notify_settings.known = false;});
    rejected([](Snapshot& s){s.peer_notify_settings.push_back(s.peer_notify_settings[0]);});
    rejected([](Snapshot& s){s.forum_topics[0].topics[0].notify_settings.mute_until = -1;});
    rejected([](Snapshot& s){auto large=s.histories[0][0];large.text.assign(1024U*1024U,'x');s.histories[0].assign(40,large);});
    assert(error == "dialog cache is too large");
    const auto corrupt = [&](const std::string& marker, int relative, std::uint32_t value, int width) {
        auto malformed = durable;
        const auto found = std::search(malformed.begin(), malformed.end(), marker.begin(), marker.end());
        assert(found != malformed.end());
        const auto offset = static_cast<std::size_t>(found - malformed.begin() + relative);
        for (int i = 0; i < width; ++i) malformed[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
        malformed.resize(malformed.size() - 32);
        mtproto::Sha256Digest digest{};assert(mtproto::sha256_digest(malformed.data(), malformed.size(), digest));
        malformed.insert(malformed.end(), digest.begin(), digest.end());
        const auto bad_path = path + ".bad";
        std::ofstream bad(bad_path, std::ios::binary);bad.write(reinterpret_cast<const char*>(malformed.data()), malformed.size());bad.close();
        Snapshot rejected;assert(!cache::load_dialog_cache(bad_path, 42, rejected, error));
        assert(bytes(path) == durable);
    };
    corrupt("Question?", -4, 4097, 4);  // string bound before allocation
    corrupt("Question?", 13, 65535, 2); // unknown poll flags
    corrupt("Question?", 15, 33, 4);    // poll option bound
    corrupt("Input", 5, 17, 4);        // keyboard row bound
    corrupt("Button", -5, 255, 1);     // button kind
    assert(!cache::load_dialog_cache(path, 999, restored, error));
    std::filesystem::remove_all(temporary);
    std::cout << "PASS: independent v13/v14 migration, rich payload in every history/preview, mute inheritance, bounds, 32MiB ceiling, no-overwrite and account isolation\n";
}
