// Sporegram host preview — the fixture. All names, numbers and messages are
// fictional.

#include "fixture.hpp"

#include <ctime>
#include <utility>

#include "tg3ds/app/voice_note.hpp"

namespace preview {
namespace {

std::vector<std::uint8_t> g_photo;

std::int32_t now_s() { return static_cast<std::int32_t>(std::time(nullptr)); }

// "HH:MM" of a timestamp, local time — what the controller writes into
// Message::time.
std::string clock_of(std::int32_t ts) {
    const std::time_t when = ts;
    std::tm parts{};
    localtime_r(&when, &parts);
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d", parts.tm_hour,
                  parts.tm_min);
    return buffer;
}

tg3ds::Dialog dialog(std::int64_t id, const char* title, const char* preview,
                     const char* time, int unread, tg3ds::DialogKind kind) {
    tg3ds::Dialog d;
    d.id = id;
    d.title = title;
    d.preview = preview;
    d.time = time;
    d.unread = unread;
    d.kind = kind;
    return d;
}

struct Builder {
    std::vector<tg3ds::Message> out;
    std::int64_t next_id = 5001;
    std::int32_t ts = 0;

    tg3ds::Message& add(const char* author, const char* text, bool outgoing,
                        int minutes_later = 2) {
        ts += minutes_later * 60;
        tg3ds::Message m(next_id++, author, text, clock_of(ts), outgoing);
        m.timestamp = ts;
        m.read = outgoing;
        out.push_back(std::move(m));
        return out.back();
    }
    tg3ds::Message& reply(const char* author, const char* text, bool outgoing,
                          std::size_t to_index) {
        const tg3ds::Message target = out[to_index];
        tg3ds::Message& m = add(author, text, outgoing);
        m.reply_to_message_id = static_cast<std::int32_t>(target.id);
        m.reply_author = target.outgoing ? "Вы" : target.author;
        m.reply_preview = target.text.empty() ? target.attachment : target.text;
        return m;
    }
};

std::vector<std::uint8_t> waveform() {
    std::vector<std::uint8_t> raw(100);
    for (std::size_t i = 0; i < raw.size(); ++i) {
        // A spoken phrase: swells and pauses, never flat.
        const unsigned v = static_cast<unsigned>((i * 7 + (i * i) % 13) % 32);
        raw[i] = static_cast<std::uint8_t>((i % 17 < 3) ? 2 : v);
    }
    return tg3ds::app::voice_note::pack_waveform_5bit(raw);
}

// The scripted conversation: Алиса, a direct chat, ~16 messages across two
// days with replies, entities, a reaction, a voice note and a photo.
std::vector<tg3ds::Message> alice_history() {
    Builder b;
    // Yesterday evening, then this morning.
    b.ts = now_s() - 26 * 3600;
    b.add("Алиса Морозова", "Привет! Ты уже видел новый трейлер?", false);
    b.add("Вы", "Ещё нет, вечером посмотрю 🎬", true);
    b.add("Алиса Морозова",
          "Обязательно. Там наконец показали открытый мир, и он огромный.",
          false, 5);
    b.ts = now_s() - 3 * 3600;
    b.add("Алиса Морозова", "Доброе утро ☀️ Ну что, посмотрел?", false);
    {
        tg3ds::Message& m = b.reply("Вы",
                                    "Посмотрел! Выглядит отлично, особенно музыка.",
                                    true, 3);
        m.reactions = {{tg3ds::MessageReactionKind::Emoji, "❤️", 0, 1, false}};
    }
    b.add("Алиса Морозова", "Kind of reminds me of the old Zelda soundtrack.",
          false);
    {
        tg3ds::Message& m =
            b.add("Вы", "Exactly! Same composer, I think. Check the credits.",
                  true);
        m.entities = {{tg3ds::MessageEntityKind::Bold, 0, 8, {}, 0}};
        m.edited = true;
    }
    {
        tg3ds::Message& m = b.add("Алиса Морозова", "", false, 4);
        m.attachment = "Voice message";
        m.media.kind = tg3ds::MediaKind::Voice;
        m.media.id = 777001;
        m.media.duration = 23;
        m.media.mime_type = "audio/ogg";
        m.media.size = 41230;
        m.media.waveform = waveform();
    }
    b.add("Вы", "Слушаю… да, ты права, это он 😄", true);
    if (!g_photo.empty()) {
        tg3ds::Message& m = b.add("Алиса Морозова", "Вот скриншот из трейлера",
                                  false, 6);
        m.attachment = "Photo";
        m.media.kind = tg3ds::MediaKind::Photo;
        m.media.id = 888001;
        m.media.width = 1280;
        m.media.height = 720;
        m.media.size = 120000;
        m.media.thumbnail = g_photo;
        m.media.thumbnail_fingerprint = 0x5eed5eedULL;
    }
    {
        tg3ds::Message& m = b.add(
            "Алиса Морозова",
            "Кстати, в субботу собираемся у Димы играть в Mario Kart. Придёшь?",
            false, 10);
        m.entities = {{tg3ds::MessageEntityKind::Bold, 45, 10, {}, 0}};
    }
    b.reply("Вы", "Конечно! Возьму второй джойкон.", true, b.out.size() - 1);
    b.add("Алиса Морозова", "Отлично 👍 Начинаем в 18:00", false);
    b.add("Вы", "See you there!", true);
    {
        tg3ds::Message& m = b.add("Вы", "И захвачу пиццу 🍕", true, 1);
        m.read = false;
    }
    {
        tg3ds::Message& m = b.add("Алиса Морозова",
                                  "Только не с ананасами, пожалуйста", false, 1);
        m.reactions = {{tg3ds::MessageReactionKind::Emoji, "😂", 0, 2, true}};
    }
    return b.out;
}

std::vector<tg3ds::Message> group_history() {
    Builder b;
    b.ts = now_s() - 2 * 3600;
    b.add("Дима", "Кто в субботу?", false);
    b.add("Алиса Морозова", "Я!", false);
    b.add("Max", "Count me in, bringing snacks", false);
    b.add("Вы", "Тоже буду", true);
    b.reply("Дима", "Отлично, тогда четверо 🎮", false, 3);
    return b.out;
}

std::vector<tg3ds::Message> channel_history() {
    Builder b;
    b.ts = now_s() - 5 * 3600;
    b.add("Nintendo Новости", "Вышло обновление системы 19.0.1: улучшена стабильность.",
          false);
    b.add("Nintendo Новости",
          "Анонс Direct на следующей неделе. Ждём новостей о новых играх!",
          false, 60);
    return b.out;
}

}  // namespace

void set_photo_bytes(std::vector<std::uint8_t> bytes) { g_photo = std::move(bytes); }

tg3ds::AppModel make_ready_model() {
    tg3ds::AppModel m;
    m.phase = tg3ds::AppPhase::Ready;
    m.status.clear();
    m.connected = true;
    m.can_compose = m.can_react = m.can_forward = true;
    m.account_id = 4242;
    m.account_name = "Иван Петров";
    m.account_phone = "+7 ••• ••• 12 34";
    m.last_sync = "только что";
    m.cached_message_count = 1832;
    m.dialog_cache_bytes = 412 * 1024;
    m.media_cache_bytes = 37 * 1024 * 1024;
    m.available_reactions = {"👍", "❤️", "😂", "😮", "😢", "🔥", "🎉", "👏"};

    using K = tg3ds::DialogKind;
    m.dialogs = {
        dialog(1001, "Алиса Морозова", "Только не с ананасами, пожалуйста",
               "12:41", 2, K::Direct),
        dialog(1002, "Избранное", "Список игр на выходные", "11:02", 0, K::Saved),
        dialog(1003, "Игровой клуб 🎮", "Дима: Отлично, тогда четверо 🎮",
               "10:15", 14, K::Group),
        dialog(1004, "Nintendo Новости", "Анонс Direct на следующей неделе",
               "09:30", 3, K::Channel),
        dialog(1005, "Max Fischer", "Thanks, got it!", "Вчера", 0, K::Direct),
        dialog(1006, "Мама", "Позвони, когда будешь свободен", "Вчера", 1,
               K::Direct),
        dialog(1007, "Speedrun Community", "Lena: new PB on Odyssey 1:00:12",
               "Пн", 128, K::Group),
        dialog(1008, "Сергей Ковалёв", "Договорились, до встречи", "Вс", 0,
               K::Direct),
        dialog(1009, "Retro Games Market", "Продам GameCube, полный комплект",
               "12.10", 0, K::Channel),
        dialog(1010, "Ольга", "📷 Фото", "10.10", 0, K::Direct),
    };
    m.dialogs[0].pinned = true;
    m.dialogs[1].pinned = true;
    m.dialogs[3].writable = false;
    m.dialogs[8].writable = false;
    m.dialogs[7].preview_outgoing = true;
    return m;
}

std::vector<tg3ds::Dialog> archived_dialogs() {
    using K = tg3ds::DialogKind;
    return {
        dialog(2001, "Старый чат курса", "Всем спасибо, курс завершён!", "03.09",
               0, K::Group),
        dialog(2002, "Deals & Discounts", "eShop sale: up to -70%", "01.09", 5,
               K::Channel),
        dialog(2003, "Пётр (старый номер)", "Ок", "15.08", 0, K::Direct),
    };
}

tg3ds::AppModel make_login_model() {
    tg3ds::AppModel m;
    m.phase = tg3ds::AppPhase::AuthQr;
    m.status = "Scan the QR code";
    m.connected = true;
    // A syntactically real tg:// login link with a made-up token.
    m.auth_qr_url = "tg://login?token=AQIDBAUGBwgJCgsMDQ4PEBESExQVFhcYGRobHB0eHyA";
    m.auth_qr_expires = static_cast<std::int32_t>(std::time(nullptr)) + 30;
    return m;
}

std::vector<tg3ds::Message> history_for(const tg3ds::Dialog& d) {
    switch (d.id) {
        case 1001: return alice_history();
        case 1003: return group_history();
        case 1004: return channel_history();
        default: break;
    }
    Builder b;
    b.ts = now_s() - 3600;
    b.add(d.title.c_str(), d.preview.c_str(), false);
    return b.out;
}

}  // namespace preview
