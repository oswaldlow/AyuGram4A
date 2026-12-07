#include "tg3ds/ui/conversation_view.hpp"

#include <citro2d.h>

#include <algorithm>
#include <functional>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

#include "tg3ds/app/voice_note.hpp"
#include "tg3ds/ui/audio_player.hpp"
#include "tg3ds/ui/fonts.hpp"
#include "tg3ds/ui/media_renderer.hpp"
#include "tg3ds/ui/message_links.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/unicode.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

constexpr float kLargeEmojiSize = 120.0f;
constexpr float kLine = r::metric::bubble_line;  // 16
constexpr float kPadTop = 4.0f;
constexpr float kMetaRow = 18.0f;
constexpr float kFailRow = 15.0f;
constexpr float kAttachmentRow = 34.0f;
constexpr float kVoiceMediaHeight = 42.0f;
constexpr float kReplyRow = 44.0f;
constexpr float kForwardRow = 16.0f;
constexpr float kReactionRow = 28.0f;
constexpr float kMediaWidth = 220.0f;
constexpr float kBubbleGap = 4.0f;
constexpr float kEdgeRow = 17.0f;
constexpr float kAuthorRow = 18.0f;
constexpr float kDateRow = 21.0f;
constexpr float kBubblePad = 9.0f;

bool shows_state_line(const Message& message) {
    return message.outgoing &&
           (message.state == MessageState::Failed || message.state == MessageState::Unknown);
}

// Server error codes such as PEER_FLOOD are not sentences; say what the
// user can do. Human text produced elsewhere passes through unchanged.
std::string human_error(const std::string& code) {
    if (code.empty()) return {};
    for (const char c : code)
        if (!(std::isupper(static_cast<unsigned char>(c)) ||
              std::isdigit(static_cast<unsigned char>(c)) || c == '_'))
            return code;
    static const struct {
        const char* prefix;
        const char* text;
    } known[] = {
        {"PEER_FLOOD", "Telegram limits your messages for now. Try later"},
        {"FLOOD_WAIT", "Too many requests. Wait a bit and retry"},
        {"SLOWMODE_WAIT", "Slow mode: wait before sending again"},
        {"CHAT_WRITE_FORBIDDEN", "You cannot write in this chat"},
        {"CHAT_RESTRICTED", "Sending is restricted in this chat"},
        {"CHAT_ADMIN_REQUIRED", "Only admins can send here"},
        {"USER_IS_BLOCKED", "This user has blocked you"},
        {"USER_BANNED_IN_CHANNEL", "You are banned from this chat"},
        {"INPUT_USER_DEACTIVATED", "This account was deleted"},
        {"MESSAGE_TOO_LONG", "The message is too long"},
        {"MESSAGE_EMPTY", "The message is empty"},
        {"MEDIA_EMPTY", "The attachment is empty"},
        {"MSG_ID_INVALID", "The message no longer exists"},
        {"PHOTO_INVALID_DIMENSIONS", "Photo size is not supported"},
        {"FILE_PARTS_INVALID", "The upload was rejected"},
    };
    for (const auto& item : known)
        if (code.rfind(item.prefix, 0) == 0) return item.text;
    std::string text;
    for (const char c : code)
        text += c == '_' ? ' ' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (!text.empty())
        text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
    return text;
}

std::string failure_hint(const Message& message) {
    if (message.state == MessageState::Unknown) return "Not confirmed. A to fix";
    if (!message.error.empty()) return human_error(message.error);
    return "Not sent. A to retry";
}

float rich_text_width_adapter(void*, float size, const std::string& text) {
    return r::text_width(size, text);
}

const TextMeasure kRichTextMeasure{
    nullptr, rich_text_width_adapter,
    [](void*, float size, const std::string& text, std::uint16_t style) {
        return r::styled_text_width(size, text, style);
    }};

void draw_reader_footer(const std::string& primary, const char* back, bool can_reply,
                        bool has_actions) {
    r::footer();
    // This bar used to be two rows of 9-px prose, the first of them painted at
    // y=215 - three pixels above the footer it belonged to - while every other
    // screen in the app spells its keys with chips. Same chips here, same
    // order: the A action, the way out, then what else this message offers.
    // "Pad Move" comes last because a d-pad moving a selection is the one
    // thing nobody needs told; "Right Latest" is not, so it is ranked above it.
    float x = 8;
    if (!primary.empty()) x = r::key_hint(x, "A", primary.c_str());
    x = r::key_hint(x, "B", back);
    // A already opens the same sheet for own messages: one "Actions" hint.
    if (has_actions && primary != "Actions") x = r::key_hint(x, "X", "Actions");
    if (can_reply) x = r::key_hint(x, "SELECT", "Reply");
    // "Right Latest" is not here: it only matters while messages are waiting
    // below, and the badge on that pill says it exactly then.
    r::key_hint(x, "Pad", "Move");
}

float content_top_for_model(const AppModel& model) {
    float content_top = r::metric::chat_header + 2;
    if (!model.connected || model.phase == AppPhase::SyncingDialogs ||
        model.phase == AppPhase::Error) {
        content_top += 22;
    }
    return content_top;
}

bool large_emoji_message(const Message& message) {
    if (message.service || message.media.kind != MediaKind::None || !message.attachment.empty() ||
        !is_single_display_emoji(message.text))
        return false;
    // Keep formatting, spoilers, links and quotes on the rich text path.
    // A full-span custom emoji is still one emoji; its document renders below.
    std::int32_t units = 0;
    if (!message.entities.empty())
        for (std::size_t i = 0; i < message.text.size();) {
            const auto cp = utf8_decode(message.text, i);
            units += cp.value > 0xffff ? 2 : 1;
            i += cp.width;
        }
    for (const auto& entity : message.entities) {
        if (entity.kind != MessageEntityKind::CustomEmoji || entity.offset != 0 ||
            entity.length != units)
            return false;
    }
    return message.entities.size() <= 1;
}

float message_height(const AppModel& model, const Message& message, std::size_t line_count) {
    if (message.sponsored)
        return sponsored_card_geometry(line_count, message.media.kind != MediaKind::None).height;
    float height =
        kPadTop + (large_emoji_message(message) ? kLargeEmojiSize : line_count * kLine) + kMetaRow;
    if (conversation_shows_author(model, message)) height += kAuthorRow;
    if (message.forwarded) height += kForwardRow;
    if (message.reply_to_message_id > 0) height += kReplyRow;
    if (message.media.kind != MediaKind::None) {
        height += message.media.kind == MediaKind::Voice
                      ? kVoiceMediaHeight
                      : media_preview_height(message, kMediaWidth);
    } else if (!message.attachment.empty()) {
        height += kAttachmentRow;
    }
    if (!message.reactions.empty()) height += kReactionRow;
    if (shows_state_line(message)) height += kFailRow;
    return height;
}

void draw_rich_line(const AppModel& model, const RichTextLine& line, float x, float y, u32 ink,
                    float max_width, bool revealed) {
    if (line.block_style) {
        r::rect(x, y, max_width, kLine, r::color::bottom);
        if (line.block_style & TextQuote) r::rect(x, y, 2, kLine, r::color::blue);
    }
    float cursor = x + line.indent;
    const float right = x + max_width;
    for (const RichTextRun& run : line.runs) {
        if (cursor >= right) break;
        const float run_width = std::min(run.width, std::max(0.0f, right - cursor));
        if ((run.style & TextSpoiler) && !revealed) {
            // Do not draw or schedule emoji textures behind the opaque mask.
            r::rounded(cursor, y + 2, run_width, kLine - 4, 2, r::color::muted);
            cursor += run.width;
            continue;
        }
        if ((run.style & TextMono) && !(line.block_style & TextPre))
            r::rect(cursor, y, run_width, kLine, r::color::bottom);
        const u32 run_ink = run.style & TextLink ? r::color::blue : ink;
        if (run.drawable_custom_emoji) {
            bool rendered = false;
            const CustomEmojiAsset* asset =
                find_custom_emoji_asset(model.custom_emoji_documents, run.custom_emoji_id);
            if (asset != nullptr && is_drawable_custom_emoji(*asset)) {
                Message image;
                image.id = asset->document_id;
                image.media = asset->media;
                rendered = draw_media_thumbnail(image, cursor, y + 1.0f, kInlineCustomEmojiWidth,
                                                std::min(kInlineCustomEmojiWidth, kLine - 2.0f));
            }
            if (rendered) {
                cursor += kInlineCustomEmojiWidth;
            } else {
                r::line(cursor, y, r::type::body, ink, run.text,
                        std::min(kInlineCustomEmojiWidth, std::max(0.0f, right - cursor)));
                // The rich layout reserved one image box. Keep that geometry
                // even if a thumbnail is corrupt or temporarily evicted, so
                // following text neither jumps nor leaks past the bubble.
                cursor += kInlineCustomEmojiWidth;
            }
            continue;
        }
        r::styled_line(cursor, y, r::type::body, run_ink, run.text, run_width, run.style);
        if (run.style & TextUnderline) r::rect(cursor, y + 15, run_width, 1, run_ink, 0.52f);
        if (run.style & TextStrike) r::rect(cursor, y + 10, run_width, 1, run_ink, 0.52f);
        cursor += run.width;
    }
}

const CustomEmojiAsset* custom_reaction_asset(const AppModel& model,
                                              const MessageReaction& reaction) {
    if (reaction.kind != MessageReactionKind::CustomEmoji || reaction.custom_emoji_id == 0) {
        return nullptr;
    }
    return find_custom_emoji_asset(model.custom_emoji_documents, reaction.custom_emoji_id);
}

bool is_drawable_custom_reaction(const AppModel& model, const MessageReaction& reaction) {
    const CustomEmojiAsset* asset = custom_reaction_asset(model, reaction);
    return asset != nullptr && is_drawable_custom_emoji(*asset);
}

std::string reaction_label(const AppModel& model, const MessageReaction& reaction) {
    std::string label;
    switch (reaction.kind) {
        case MessageReactionKind::Emoji:
            label = reaction.emoji;
            break;
        case MessageReactionKind::CustomEmoji: {
            const CustomEmojiAsset* asset = custom_reaction_asset(model, reaction);
            // Remote/corrupt assets retain their alt, so an inline media miss
            // can never make a reaction disappear.
            label = asset != nullptr && !asset->media.alt.empty() ? asset->media.alt : "Custom";
            break;
        }
        case MessageReactionKind::Paid:
            label = "Paid";
            break;
    }
    if (reaction.count > 1) label += " " + std::to_string(reaction.count);
    return label;
}

float reaction_chip_width(const AppModel& model, const MessageReaction& reaction) {
    if (is_drawable_custom_reaction(model, reaction) ||
        reaction.kind == MessageReactionKind::Emoji) {
        float content = 16.0f;
        if (reaction.count > 1) {
            content += 3.0f + r::text_width(r::type::meta, std::to_string(reaction.count));
        }
        return std::min(88.0f, std::max(28.0f, content + 12.0f));
    }
    return std::min(
        88.0f,
        std::max(28.0f, r::text_width(r::type::meta, reaction_label(model, reaction)) + 14.0f));
}

float reaction_row_width(const AppModel& model, const Message& message) {
    constexpr float kMaxWidth = 216.0f;
    float width = 0.0f;
    for (std::size_t index = 0; index < message.reactions.size(); ++index) {
        const float chip = reaction_chip_width(model, message.reactions[index]);
        const float next = width == 0.0f ? chip : width + 4.0f + chip;
        if (next > kMaxWidth) {
            // Leave space for an honest overflow marker instead of silently
            // pretending the later server reactions do not exist.
            return width + 28.0f;
        }
        width = next;
    }
    return width;
}

void draw_reaction_row(const AppModel& model, const Message& message, float x, float y,
                       float width) {
    float cursor = x;
    const float right = x + width;
    std::size_t hidden = 0;
    for (std::size_t index = 0; index < message.reactions.size(); ++index) {
        const MessageReaction& reaction = message.reactions[index];
        const bool drawable_custom = is_drawable_custom_reaction(model, reaction);
        const std::string label = reaction_label(model, reaction);
        const float chip = reaction_chip_width(model, reaction);
        if (cursor + chip > right) {
            hidden = message.reactions.size() - index;
            break;
        }
        const u32 fill = reaction.chosen
                             ? (message.outgoing ? r::color::overlay_strong : r::color::blue)
                             : r::color::overlay;
        const u32 ink = reaction.chosen
                            ? (message.outgoing ? r::color::ink : r::color::white)
                            : (message.outgoing ? r::color::outgoing_meta : r::color::blue);
        r::rounded(cursor, y + 5, chip, 20, 9, fill);
        bool rendered = false;
        if (drawable_custom) {
            const CustomEmojiAsset* asset = custom_reaction_asset(model, reaction);
            if (asset != nullptr) {
                Message image;
                image.id = asset->document_id;
                image.media = asset->media;
                rendered = draw_media_thumbnail(image, cursor + 6.0f, y + 7.0f, 16.0f, 16.0f);
            }
        }
        if (rendered) {
            if (reaction.count > 1) {
                const std::string count = std::to_string(reaction.count);
                r::line(cursor + 5.0f + 16.0f + 3.0f, y + 7, r::type::meta, ink, count,
                        std::max(0.0f, chip - 16.0f - 12.0f));
            }
        } else if (reaction.kind == MessageReactionKind::Emoji) {
            draw_text(cursor + 6, y + 7, 16.0f / emoji_em_units(), ink, reaction.emoji);
            if (reaction.count > 1) {
                r::line(cursor + 25, y + 7, r::type::meta, ink, std::to_string(reaction.count),
                        chip - 28);
            }
        } else {
            // A failed/evicted image or animation never makes a reaction
            // disappear; its alt remains the truthful fallback.
            r::centered(cursor + chip * 0.5f, y + 7, r::type::meta, ink, label, chip - 8);
        }
        cursor += chip + 4;
    }
    if (hidden > 0 && cursor < right) {
        const std::string label = "+" + std::to_string(hidden);
        const float chip = std::min(right - cursor, r::text_width(r::type::meta, label) + 14.0f);
        r::rounded(cursor, y + 5, chip, 20, 9, r::color::overlay);
        r::centered(cursor + chip * 0.5f, y + 7, r::type::meta,
                    message.outgoing ? r::color::outgoing_meta : r::color::dim, label, chip - 8);
    }
}

const char* media_card_label(const Message& message) {
    if (!message.attachment.empty()) return message.attachment.c_str();
    switch (message.media.kind) {
        case MediaKind::Photo:
            return "Photo";
        case MediaKind::Sticker:
            return "Sticker";
        case MediaKind::Voice:
            return "Voice message";
        case MediaKind::Audio:
            return "Audio";
        case MediaKind::VideoNote:
            return "Video message";
        case MediaKind::Video:
            return "Video";
        case MediaKind::Gif:
            return "GIF";
        case MediaKind::File:
            return "File";
        case MediaKind::None:
            break;
    }
    return "Media";
}

r::Icon media_card_icon(MediaKind kind) {
    switch (kind) {
        case MediaKind::Photo:
            return r::Icon::Picture;
        case MediaKind::Sticker:
            return r::Icon::Sticker;
        case MediaKind::Voice:
            return r::Icon::Microphone;
        case MediaKind::Audio:
            return r::Icon::Play;
        case MediaKind::VideoNote:
        case MediaKind::Video:
        case MediaKind::Gif:
            return r::Icon::Picture;
        case MediaKind::File:
            return r::Icon::File;
        case MediaKind::None:
            break;
    }
    return r::Icon::File;
}

std::string duration_label(std::int32_t seconds) {
    if (seconds <= 0) return "--:--";
    const std::int32_t minutes = seconds / 60;
    const std::int32_t remainder = seconds % 60;
    std::string result = std::to_string(minutes) + ":";
    if (remainder < 10) result += '0';
    result += std::to_string(remainder);
    return result;
}

void draw_voice_waveform(const Message& message, float x, float y, float width, float height) {
    constexpr std::size_t kBars = 24;
    const float gap = 2.0f;
    const float bar_width =
        std::max(1.0f, (width - gap * static_cast<float>(kBars - 1)) / static_cast<float>(kBars));
    const std::vector<std::uint8_t> waveform =
        app::voice_note::unpack_waveform_5bit(message.media.waveform);
    for (std::size_t index = 0; index < kBars; ++index) {
        std::uint8_t sample = 96;
        if (!waveform.empty()) {
            const std::size_t source =
                std::min(waveform.size() - 1, index * waveform.size() / kBars);
            sample =
                static_cast<std::uint8_t>(std::min<unsigned>(255U, waveform[source] * 255U / 31U));
        }
        const float normalized = std::max(0.18f, static_cast<float>(sample) / 255.0f);
        const float bar_height = height * normalized;
        const bool active =
            audio_player_is_playing(message.media.local_path) &&
            static_cast<float>(index) < audio_player_progress(message.media.local_path) * kBars;
        r::rounded(x + index * (bar_width + gap), y + (height - bar_height) / 2, bar_width,
                   bar_height, bar_width / 2.0f, active ? r::color::blue : r::color::outgoing_meta);
    }
}

void draw_media_card(const Message& message, float x, float y, float width, float height) {
    if (message.media.ttl_seconds != 0 || message.media.spoiler) {
        r::rounded(x, y, width, height, 6, r::color::panel_high);
        r::centered(x + width / 2, y + height / 2 - 8, r::type::secondary,
                    r::color::dim, message.media.ttl_seconds != 0
                        ? "Open on your phone" : "Hidden media · Open to reveal", width - 12);
        return;
    }
    const MediaKind kind = message.media.kind;
    if (kind == MediaKind::Photo || kind == MediaKind::Sticker) {
        r::rounded(x, y, width, height, 6, r::color::overlay_soft);
        const bool rendered = draw_media_thumbnail(message, x, y, width, height);
        if (!rendered) {
            r::rounded(x + 6, y + 6, 22, 22, 6, r::color::border);
            r::icon(media_card_icon(kind), x + 17, y + 17, 12, r::color::ink, r::color::border);
            r::line(x + 35, y + 8, r::type::meta, r::color::dim, media_card_label(message),
                    width - 45);
        }
        const bool photo_transfer = kind == MediaKind::Photo &&
                                    message.media.transfer_state != MediaTransferState::Remote &&
                                    message.media.transfer_state != MediaTransferState::Ready;
        const bool sticker_transfer =
            kind == MediaKind::Sticker && message.media.transfer_state != MediaTransferState::Ready;
        if (photo_transfer || sticker_transfer) {
            std::string label;
            u32 ink = r::color::white;
            u32 fill = C2D_Color32(20, 23, 29, 220);
            if (message.media.transfer_state == MediaTransferState::Failed) {
                label = "A  Retry";
                ink = r::color::danger;
            } else if (sticker_transfer &&
                       message.media.transfer_state == MediaTransferState::Remote) {
                label = "A  Download sticker";
            } else if (message.media.transfer_total > 0 && message.media.transfer_bytes > 0) {
                const std::int64_t percent = std::min<std::int64_t>(
                    99, message.media.transfer_bytes * 100 / message.media.transfer_total);
                const char* verb =
                    message.media.transfer_state == MediaTransferState::Preparing
                        ? "Preparing "
                        : (message.media.transfer_state == MediaTransferState::Uploading
                               ? "Uploading "
                               : (message.media.transfer_state == MediaTransferState::Paused
                                      ? "Paused "
                                      : "Loading "));
                label = std::string(verb) + std::to_string(percent) + "%";
            } else {
                label = message.media.transfer_state == MediaTransferState::Preparing
                            ? "Preparing"
                            : (message.media.transfer_state == MediaTransferState::Uploading
                                   ? "Uploading"
                                   : (message.media.transfer_state == MediaTransferState::Paused
                                          ? "Paused"
                                          : (kind == MediaKind::Sticker ? "Waiting for sticker"
                                                                        : "Waiting for photo")));
            }
            const float pill_width =
                std::min(width - 12.0f, r::text_width(r::type::meta, label) + 18.0f);
            const float pill_x = x + (width - pill_width) * 0.5f;
            r::rounded(pill_x, y + height - 24.0f, pill_width, 18.0f, 9.0f,
                       fill, 0.18f);
            // r::centered takes the CENTRE, not the left edge. Passing the
            // pill's left edge here drew the label centred on that edge, so
            // roughly half of it hung outside the pill.
            r::centered(x + width * 0.5f, y + height - 22.0f, r::type::meta,
                        ink, label, pill_width - 10.0f);
        }
        return;
    }

    r::rounded(x, y, width, height, 6, r::color::overlay_soft);
    if (kind == MediaKind::Voice) {
        const bool playing = audio_player_is_playing(message.media.local_path);
        r::Icon action_icon = r::Icon::Play;
        if (playing) {
            action_icon = r::Icon::Pause;
        } else if (message.media.transfer_state == MediaTransferState::Failed) {
            action_icon = r::Icon::Refresh;
        } else if (message.media.transfer_state == MediaTransferState::Remote) {
            action_icon = r::Icon::Down;
        } else if (message.media.transfer_state != MediaTransferState::Ready) {
            action_icon = r::Icon::Sending;
        }
        r::circle(x + 20, y + height / 2, 13, r::color::blue);
        r::icon(action_icon, x + 20, y + height / 2, 10, r::color::white, r::color::blue);
        std::string voice_label = "Voice message";
        if (message.media.transfer_state == MediaTransferState::Failed) {
            voice_label = "Voice failed - A to retry";
        } else if (message.media.transfer_state == MediaTransferState::Downloading) {
            voice_label = "Downloading voice";
        } else if (message.media.transfer_state == MediaTransferState::Queued) {
            voice_label = "Voice queued";
        } else if (message.media.transfer_state == MediaTransferState::Remote) {
            voice_label = "A to download voice";
        }
        r::line(x + 38, y + 4, r::type::meta, r::color::dim, voice_label, width - 78);
        r::line(x + width - 9, y + 4, r::type::meta, r::color::outgoing_meta,
                duration_label(message.media.duration), 45, C2D_AlignRight);
        draw_voice_waveform(message, x + 39, y + 21, width - 50, 13);
        return;
    }

    r::rounded(x + 6, y + 6, 22, 22, 6, r::color::border);
    r::icon(media_card_icon(kind), x + 17, y + 17, 12, r::color::ink, r::color::border);
    const bool transferring_file = kind == MediaKind::File &&
                                   message.media.transfer_state != MediaTransferState::Remote &&
                                   message.media.transfer_state != MediaTransferState::Ready;
    r::line(x + 35, y + (transferring_file ? 3 : 8), r::type::meta, r::color::dim,
            media_card_label(message), width - 45);
    if (transferring_file) {
        std::string status = "Queued";
        u32 ink = r::color::warning;
        if (message.media.transfer_state == MediaTransferState::Failed) {
            status = "Failed - A to retry or cancel";
            ink = r::color::danger;
        } else if (message.media.transfer_state == MediaTransferState::Preparing) {
            status = "Preparing";
        } else if (message.media.transfer_state == MediaTransferState::Uploading) {
            status = "Uploading";
        } else if (message.media.transfer_state == MediaTransferState::Paused) {
            status = "Paused";
        }
        if (message.media.transfer_total > 0 && message.media.transfer_bytes > 0) {
            status += " " +
                      std::to_string(std::min<std::int64_t>(
                          99, message.media.transfer_bytes * 100 / message.media.transfer_total)) +
                      "%";
        }
        r::line(x + 35, y + 17, r::type::micro, ink, status, width - 45);
    }
}

void draw_conversation_header(const AppModel& model, const Dialog& dialog) {
    // Draw the chrome after the scrolled document so a partially visible
    // bubble can never paint over the fixed header.
    r::rect(0, 0, 400, r::metric::chat_header, r::color::bottom);
    if (dialog.kind == DialogKind::Saved) {
        r::avatar_saved(17, 12, 9);
    } else {
        r::dialog_avatar(model, dialog, 17, 12, 9);
    }
    const bool presence = model.connected && !model.active_presence.empty();
    if (model.active_topic_id > 0) {
        r::line(33, 0, r::type::body, r::color::ink,
                model.active_topic_title.empty() ? "Topic" : model.active_topic_title, 220);
        r::line(33, 11, r::type::meta, r::color::dim,
                presence ? dialog.title + " · " + model.active_presence : dialog.title, 280);
    } else {
        r::line(33, presence ? 0 : 4, r::type::body, r::color::ink, dialog.title,
                presence ? 280 : 220);
        if (presence) r::line(33, 11, r::type::meta, r::color::dim, model.active_presence, 280);
    }
    if (model.active_topic_id > 0) {
        // The parent forum is already the secondary breadcrumb above.
    } else if (dialog.kind == DialogKind::Saved) {
        const float name_w = r::text_width(r::type::body, dialog.title);
        r::line(33 + name_w + 6, 6, r::type::meta, r::color::dim, "notes to self", 90);
    } else if (dialog.kind == DialogKind::Folder) {
        r::line(41, 13, r::type::meta, r::color::dim, "folder", 150);
    } else if (!presence &&
               (dialog.kind == DialogKind::Group || dialog.kind == DialogKind::Channel)) {
        // The title is clipped to 220 px: the tag must follow the clipped
        // width, not run under the status pill.
        const float name_w = std::min(220.0f, r::text_width(r::type::body, dialog.title));
        r::line(33 + name_w + 6, 6, r::type::meta, r::color::dim,
                dialog.kind == DialogKind::Channel ? "channel" : "group", 60);
    }
    r::status_pill(392, 4, model);
}

void draw_connection_banner(const AppModel& model, float content_top) {
    if (model.connected && model.phase != AppPhase::SyncingDialogs &&
        model.phase != AppPhase::Error) {
        return;
    }

    std::string banner;
    u32 fill = r::color::blue_dark;
    u32 ink = r::color::blue;
    if (!model.connected) {
        banner = model.status == "Resumed" ? "Resumed · reconnecting"
                                           : (model.phase == AppPhase::SessionRevoked
                                                  ? "Saved chat · sign in to update"
                                                  : "Offline: history from cache, sending paused");
        fill = r::color::banner;
        ink = r::color::banner_ink;
    } else if (model.phase == AppPhase::Error) {
        banner = model.status.empty() ? "Telegram did not answer" : model.status;
        fill = r::color::failed;
        ink = r::color::danger;
    } else {
        banner = model.status.empty() ? "Syncing..." : model.status;
    }
    const float banner_y = content_top - 22;
    // The banner owns its band: a scrolled bubble must never show through
    // it or keep its timestamp visible underneath.
    r::rect(0, r::metric::chat_header, 400, content_top - r::metric::chat_header, r::color::top);
    // meta text measures ~15.4 px with the console font, so a 16 px strip is
    // barely taller than its own label and the text sits low in it. 18 px is
    // what the other badges use.
    r::rounded(8, banner_y, (r::surface_width() - 16), 18, 9, fill);
    r::centered(r::surface_width() / 2, banner_y + 2, r::type::meta, ink, banner, 370);
}

void draw_delivery_mark(const Message& message, float right, float y) {
    switch (message.state) {
        case MessageState::Confirmed:
            if (message.read) {
                // Telegram convention: overlapping double check means read;
                // a single check remains delivered-to-server only.
                r::icon(r::Icon::Check, right - 8, y + 6, 9, r::color::check);
                r::icon(r::Icon::Check, right - 4, y + 6, 9, r::color::check);
            } else {
                r::icon(r::Icon::Check, right - 5, y + 6, 9, r::color::check);
            }
            break;
        case MessageState::Sending:
            r::icon(r::Icon::Sending, right - 5, y + 6, 8, r::color::dim);
            break;
        case MessageState::Queued:
            r::icon(r::Icon::Clock, right - 5, y + 6, 9, r::color::dim);
            break;
        case MessageState::Failed:
            r::line(right, y, r::type::meta, r::color::danger, "!", 10, C2D_AlignRight);
            break;
        case MessageState::Unknown:
            r::line(right, y, r::type::meta, r::color::warning, "?", 10, C2D_AlignRight);
            break;
    }
}

}  // namespace

const std::vector<RichTextLine>& MessageLayoutCache::lines(
    std::size_t index, const Message& message,
    const std::vector<CustomEmojiAsset>& custom_emoji_assets, std::uint64_t custom_emoji_revision,
    std::uint64_t document_epoch) {
    return cache_.lines(index, message, custom_emoji_assets, custom_emoji_revision,
                        kRichTextMeasure, r::type::body, kWrapWidth, quotes.revealed(message),
                        document_epoch);
}

std::size_t MessageLayoutCache::line_count(std::size_t index, const Message& message,
                                           const std::vector<CustomEmojiAsset>& custom_emoji_assets,
                                           std::uint64_t custom_emoji_revision,
                                           std::uint64_t document_epoch) {
    return cache_.line_count(index, message, custom_emoji_assets, custom_emoji_revision,
                             kRichTextMeasure, r::type::body, kWrapWidth, quotes.revealed(message),
                             document_epoch);
}

void MessageLayoutCache::clear() {
    cache_.clear();
    spoilers.clear();
    quotes.clear();
    metrics_owner_ = nullptr;
    metrics_ = {};
}

const ConversationMetrics& MessageLayoutCache::metrics(const AppModel& model) {
    const float content_top = content_top_for_model(model);
    const bool group = model.selected_dialog < model.dialogs.size() &&
                       model.dialogs[model.selected_dialog].kind == DialogKind::Group;
    const auto dialog =
        model.selected_dialog < model.dialogs.size() ? model.dialogs[model.selected_dialog].id : 0;
    if (metrics_owner_ && (metrics_owner_ != &model || metrics_account_ != model.account_id ||
                           metrics_dialog_ != dialog || metrics_topic_ != model.active_topic_id))
        cache_.clear();
    if (model.message_layout_revision != 0 && metrics_owner_ == &model &&
        metrics_revision_ == model.message_layout_revision &&
        (metrics_emoji_revision_ == model.custom_emoji_revision || !metrics_uses_custom_emoji_) &&
        metrics_quote_revision_ == quotes.revision() && metrics_account_ == model.account_id &&
        metrics_dialog_ == dialog && metrics_topic_ == model.active_topic_id &&
        metrics_group_ == group && metrics_unread_id_ == unread_divider_id_ &&
        metrics_.offsets.size() == model.messages.size()) {
        // The connection banner changes only the viewport, not bubble widths
        // or offsets. It must not trigger a history-wide geometry pass.
        metrics_.content_top = content_top;
        metrics_.viewport = std::max(0.0f, 240.0f - content_top);
        metrics_emoji_revision_ = model.custom_emoji_revision;
        return metrics_;
    }
    // Revision zero is used by hand-built models/fixtures: keep their existing
    // content-based behavior when they mutate records without publishing epochs.
    ++geometry_rebuilds_;
    metrics_owner_ = &model;
    metrics_revision_ = model.message_layout_revision;
    metrics_emoji_revision_ = model.custom_emoji_revision;
    metrics_quote_revision_ = quotes.revision();
    metrics_account_ = model.account_id;
    metrics_dialog_ = dialog;
    metrics_topic_ = model.active_topic_id;
    metrics_group_ = group;
    metrics_unread_id_ = unread_divider_id_;
    metrics_uses_custom_emoji_ = false;
    auto& metrics = metrics_;
    metrics.content_top = content_top_for_model(model);
    metrics.viewport = std::max(0.0f, 240.0f - metrics.content_top);
    metrics.total = kEdgeRow + kBubbleGap;

    metrics.offsets.resize(model.messages.size());
    metrics.heights.resize(model.messages.size());
    metrics.dates.assign(model.messages.size(), {});
    metrics.unread_index = static_cast<std::size_t>(-1);
    std::string previous_date;
    for (std::size_t i = 0; i < model.messages.size(); ++i) {
        const Message& message = model.messages[i];
        metrics_uses_custom_emoji_ =
            metrics_uses_custom_emoji_ ||
            std::any_of(message.entities.begin(), message.entities.end(),
                        [](const MessageEntity& entity) {
                            return entity.kind == MessageEntityKind::CustomEmoji;
                        });
        const std::size_t rows =
            line_count(i, message, model.custom_emoji_documents, model.custom_emoji_revision,
                       model.message_layout_revision);
        const std::string date = conversation_date_label(message.timestamp);
        if (!date.empty() && date != previous_date) {
            metrics.dates[i] = date;
            metrics.total += kDateRow;
        }
        if (!date.empty()) previous_date = date;
        if (unread_divider_id_ > 0 && message.id == unread_divider_id_) {
            metrics.unread_index = i;
            metrics.total += kDateRow;
        }
        metrics.offsets[i] = metrics.total;
        metrics.heights[i] = message_height(model, message, rows);
        metrics.total += metrics.heights[i] + kBubbleGap;
    }
    return metrics;
}

const ConversationMetrics& measure_conversation(const AppModel& model, MessageLayoutCache& layout) {
    return layout.metrics(model);
}

std::pair<std::size_t, std::size_t> conversation_visible_range(const ConversationMetrics& metrics,
                                                               float scroll, float margin) {
    const auto count = metrics.offsets.size();
    std::size_t low = 0, high = count;
    while (low < high) {
        const auto mid = low + (high - low) / 2;
        if (metrics.offsets[mid] + metrics.heights[mid] < scroll - margin)
            low = mid + 1;
        else
            high = mid;
    }
    const auto first = low;
    const auto end = std::upper_bound(metrics.offsets.begin() + first, metrics.offsets.end(),
                                      scroll + metrics.viewport + margin);
    return {first, static_cast<std::size_t>(end - metrics.offsets.begin())};
}

float conversation_scroll_max(const AppModel& model, MessageLayoutCache& layout) {
    const ConversationMetrics& metrics = measure_conversation(model, layout);
    return std::max(0.0f, metrics.total - metrics.viewport);
}

void draw_conversation_top(const AppModel& model, MessageLayoutCache& layout,
                           std::size_t focused_message, float requested_scroll,
                           std::size_t unseen_below, bool show_sponsored) {
    r::begin_top();
    if (model.selected_dialog >= model.dialogs.size()) return;
    const Dialog& dialog = model.dialogs[model.selected_dialog];

    const ConversationMetrics& metrics = measure_conversation(model, layout);
    const float content_top = metrics.content_top;

    if (model.messages.empty()) {
        std::string empty_line;
        if (model.history_loading) {
            empty_line = "Loading messages...";
        } else if (model.history_complete) {
            empty_line = "No messages in this conversation yet";
        } else {
            empty_line = model.detail.empty() ? model.status : model.detail;
        }
        r::centered(r::surface_width() / 2, 105, r::type::body, r::color::dim, empty_line, 330);
        draw_connection_banner(model, content_top);
        draw_conversation_header(model, dialog);
        return;
    }

    const std::size_t count = model.messages.size();
    const std::size_t selected = std::min(focused_message, count - 1);
    const float max_scroll = std::max(0.0f, metrics.total - metrics.viewport);
    const float scroll = std::clamp(requested_scroll, 0.0f, max_scroll);

    // Linked 3DS targets are tilted: screen (x,y) maps to GPU (239-y,x).
    // Flush on both sides so every document draw, including text/images at
    // different depth values, is clipped below the fixed chrome.
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, static_cast<u32>(240.0f - content_top), 400);

    // Edge row above the oldest bubble.
    const float edge_y = content_top - scroll;
    if (edge_y + kEdgeRow >= content_top && edge_y < 240) {
        if (model.history_complete) {
            r::centered(r::surface_width() / 2, edge_y + 2, r::type::meta, r::color::faint, "Beginning of chat", 360);
        } else if (model.history_loading) {
            r::centered(r::surface_width() / 2, edge_y + 2, r::type::meta, r::color::dim, "Loading...", 360);
            r::waiting_dots(200, edge_y + 15, r::color::blue);
        } else {
            const char* label =
                model.connected ? "earlier messages" : "reconnect for earlier messages";
            const float w = r::text_width(r::type::meta, label);
            r::icon(r::Icon::Up, 200 - w / 2 - 8, edge_y + 8, 8, r::color::faint);
            r::line(200 - w / 2, edge_y + 2, r::type::meta, r::color::faint, label, 300);
        }
    }

    // The message you are on sits at the screen surface; the rest of the
    // conversation steps back from it, and detail inside a bubble steps back
    // again. Nothing in the document comes forward.
    stereo::set_layer(stereo::depth::kNear);
    const auto visible = conversation_visible_range(metrics, scroll, kDateRow * 2);
    for (std::size_t i = visible.first; i < visible.second; ++i) {
        const float y = content_top + metrics.offsets[i] - scroll;
        const float height = metrics.heights[i];
        const bool unread_row = i == metrics.unread_index;
        // Rows above the bubble: [date] [unread divider] bubble.
        const float date_y = y - kDateRow - (unread_row ? kDateRow : 0.0f);
        const stereo::ScopedLayer separators(stereo::depth::kDeep);
        if (!metrics.dates[i].empty() && date_y + kDateRow >= content_top && date_y < 240) {
            r::centered(r::surface_width() / 2, date_y + 3, r::type::meta, r::color::muted, metrics.dates[i], 360);
        }
        if (unread_row && y >= content_top && y - kDateRow < 240) {
            r::rounded(8, y - kDateRow + 2, (r::surface_width() - 16), kDateRow - 4, 4, r::color::blue_dark);
            r::centered(r::surface_width() / 2, y - kDateRow + 3, r::type::meta, r::color::blue, "Unread messages",
                        360);
        }
        if (y + height < content_top || y > 240) continue;
        const stereo::ScopedLayer bubble_layer(i == focused_message ? stereo::depth::kGlass
                                                                      : stereo::depth::kNear);

        const Message& message = model.messages[i];
        const std::vector<RichTextLine>& lines =
            layout.lines(i, message, model.custom_emoji_documents, model.custom_emoji_revision,
                         model.message_layout_revision);
        if (message.sponsored) {
            if (!show_sponsored) continue;
            const auto& ad = *message.sponsored;
            const auto g = sponsored_card_geometry(lines.size(), message.media.kind != MediaKind::None);
            const u32 accents[] = {C2D_Color32(224,93,91,255), C2D_Color32(225,148,74,255),
                C2D_Color32(155,118,220,255), C2D_Color32(97,170,99,255), C2D_Color32(69,164,176,255),
                r::color::blue, C2D_Color32(207,112,160,255)};
            const u32 accent = ad.color >= 0 && ad.color < 7 ? accents[ad.color] : r::color::blue;
            r::rounded(44, y, 306, g.height, 10, r::color::panel);
            r::rect(44, y + 10, 3, g.height - 20, accent);
            if (ad.photo.kind != MediaKind::None) {
                Message profile; profile.id = message.id; profile.media = ad.photo;
                draw_media_thumbnail(profile, 8, y + 4, 30, 30);
            }
            r::line(54, y + 6, r::type::body, accent, ad.title, 272);
            r::line(54, y + 26, r::type::meta, r::color::dim,
                    ad.recommended ? "Recommended" : "Sponsored", 272);
            float text_y = y + g.text_top;
            for (const auto& line : lines) {
                draw_rich_line(model, line, 54, text_y, r::color::ink, 272, false);
                text_y += kLine;
            }
            if (g.media_height > 0) {
                if (!draw_media_thumbnail(message, 54, y + g.media_top, 272, g.media_height)) {
                    r::rounded(54, y + g.media_top, 272, g.media_height, 6, r::color::panel_high);
                    r::centered(190, y + g.media_top + 32, r::type::body, r::color::dim,
                                message.media.kind == MediaKind::Photo ? "Photo" : "Video", 252);
                }
            }
            r::rounded(54, y + g.button_top + 3, 272, 28, 7, r::color::blue_dark);
            r::centered(190, y + g.button_top + 7, r::type::body, r::color::blue,
                        ad.button_text.empty() ? "Open" : ad.button_text, 254);
            continue;
        }
        const bool large_emoji = large_emoji_message(message);
        float content_w = large_emoji ? kLargeEmojiSize : layout.max_line_width(i);
        const bool show_author = conversation_shows_author(model, message);
        const std::string author = message.author.empty() ? "Unknown sender" : message.author;
        if (show_author) content_w = std::max(content_w, r::text_width(r::type::secondary, author));
        if (message.forwarded) content_w = std::max(content_w, 112.0f);
        if (message.reply_to_message_id > 0) {
            content_w = std::max(content_w, 152.0f);
        }
        if (message.media.kind != MediaKind::None) {
            content_w = std::max(content_w, kMediaWidth);
        } else if (!message.attachment.empty()) {
            content_w = std::max(content_w, r::text_width(r::type::meta, message.attachment) + 40);
        }
        if (!message.reactions.empty()) {
            content_w = std::max(content_w, reaction_row_width(model, message));
        }
        const float bubble_w =
            std::clamp(content_w + kBubblePad * 2, 96.0f, r::metric::bubble_max_width);
        const float x = message.outgoing ? 392 - bubble_w : 8;
        const u32 fill =
            message.outgoing
                ? (message.state == MessageState::Failed ? r::color::failed : r::color::outgoing)
                : r::color::panel_high;
        r::bubble(x, y, bubble_w, height, 12, !message.outgoing, fill);
        if (i == selected) {
            const float rail_top = std::max(y + 4, content_top);
            const float rail_bottom = std::min(y + height - 4, 240.0f);
            if (rail_bottom > rail_top) r::focus_rail(x - 5, rail_top, rail_bottom - rail_top);
        }

        float line_y = y + kPadTop;
        if (show_author) {
            if (line_y + kAuthorRow >= content_top && line_y <= 240)
                r::line(x + kBubblePad, line_y, r::type::secondary,
                        r::author_color(std::hash<std::string>{}(author)), author,
                        bubble_w - kBubblePad * 2);
            line_y += kAuthorRow;
        }
        if (message.forwarded) {
            const u32 forward_ink = message.outgoing ? r::color::outgoing_meta : r::color::blue;
            if (line_y + kForwardRow >= content_top && line_y <= 240) {
                r::icon(r::Icon::Send, x + kBubblePad + 5, line_y + 6, 7, forward_ink,
                        message.outgoing ? r::color::outgoing : r::color::panel_high);
                r::line(x + kBubblePad + 13, line_y, r::type::micro, forward_ink,
                        "Forwarded message", bubble_w - kBubblePad * 2 - 14);
            }
            line_y += kForwardRow;
        }
        if (message.reply_to_message_id > 0) {
            const float reply_x = x + kBubblePad;
            const float reply_w = bubble_w - kBubblePad * 2;
            const u32 reply_fill =
                message.outgoing ? r::color::overlay : r::color::inset;
            const u32 reply_ink = message.outgoing ? r::color::outgoing_meta : r::color::blue;
            const std::string author =
                message.reply_author.empty() ? "Reply" : message.reply_author;
            const std::string preview =
                message.reply_preview.empty() ? "Original message" : message.reply_preview;
            if (line_y + kReplyRow >= content_top && line_y <= 240) {
                const stereo::ScopedLayer quote(stereo::depth::kDeep);
                r::rounded(reply_x, line_y, reply_w, kReplyRow - 2, 5, reply_fill);
                r::rounded(reply_x, line_y, 3, kReplyRow - 2, 1, reply_ink);
                r::line(reply_x + 7, line_y + 2, r::type::quote, reply_ink, author, reply_w - 12);
                r::line(reply_x + 7, line_y + 22, r::type::quote, r::color::ink, preview,
                        reply_w - 12);
            }
            line_y += kReplyRow;
        }
        if (message.media.kind != MediaKind::None) {
            const float media_height = message.media.kind == MediaKind::Voice
                                           ? kVoiceMediaHeight
                                           : media_preview_height(message, kMediaWidth);
            if (line_y + media_height >= content_top && line_y <= 240) {
                const stereo::ScopedLayer media(stereo::depth::kDeep);
                draw_media_card(message, x + kBubblePad, line_y, bubble_w - kBubblePad * 2,
                                media_height);
            }
            line_y += media_height;
        } else if (!message.attachment.empty()) {
            if (line_y + kAttachmentRow >= content_top && line_y <= 240) {
                r::rounded(x + kBubblePad, line_y, bubble_w - kBubblePad * 2, 30, 6,
                           r::color::overlay_soft);
                r::rounded(x + kBubblePad + 6, line_y + 4, 22, 22, 6, r::color::border);
                r::icon(r::Icon::Picture, x + kBubblePad + 17, line_y + 15, 12, r::color::ink,
                        r::color::border);
                r::line(x + kBubblePad + 35, line_y + 8, r::type::meta, r::color::dim,
                        message.attachment, bubble_w - kBubblePad * 2 - 40);
            }
            line_y += kAttachmentRow;
        }
        if (large_emoji) {
            if (line_y + kLargeEmojiSize >= content_top && line_y <= 240) {
                const float emoji_x = x + (bubble_w - kLargeEmojiSize) * 0.5f;
                bool drawn = false;
                if (!message.entities.empty()) {
                    const auto* asset = find_custom_emoji_asset(
                        model.custom_emoji_documents, message.entities.front().related_id);
                    if (asset && is_drawable_custom_emoji(*asset)) {
                        Message image;
                        image.id = asset->document_id;
                        image.media = asset->media;
                        drawn = draw_media_thumbnail(image, emoji_x, line_y, kLargeEmojiSize,
                                                     kLargeEmojiSize);
                    }
                }
                if (!drawn)
                    drawn = draw_large_emoji(message.text, emoji_x, line_y, kLargeEmojiSize, true);
                if (!drawn)
                    draw_text(emoji_x, line_y, kLargeEmojiSize / emoji_em_units(), r::color::ink,
                              message.text);
            }
            line_y += kLargeEmojiSize;
        } else {
            const auto first_line = std::min(
                lines.size(), static_cast<std::size_t>(std::max(
                                  0.0f, std::ceil((content_top - line_y - kLine) / kLine))));
            const auto end_line =
                std::min(lines.size(), static_cast<std::size_t>(std::max(
                                           0.0f, std::floor((240.0f - line_y) / kLine) + 1.0f)));
            const bool spoilers_revealed = layout.spoilers.revealed(message);
            for (std::size_t line = first_line; line < end_line; ++line) {
                draw_rich_line(model, lines[line], x + kBubblePad, line_y + line * kLine,
                               message.service ? r::color::muted : r::color::ink,
                               bubble_w - kBubblePad * 2, spoilers_revealed);
            }
            line_y += lines.size() * kLine;
        }
        if (!message.reactions.empty()) {
            if (line_y + kReactionRow >= content_top && line_y <= 240) {
                draw_reaction_row(model, message, x + kBubblePad, line_y,
                                  bubble_w - kBubblePad * 2);
            }
            line_y += kReactionRow;
        }

        // Meta row: "edited", time, and delivery mark.
        const float meta_y = y + height - (shows_state_line(message) ? kFailRow : 0) - 17;
        float right = x + bubble_w - kBubblePad;
        if (message.outgoing) {
            draw_delivery_mark(message, right, meta_y);
            right -= message.read ? 15 : 12;
        }
        if (!message.time.empty()) {
            r::line(right, meta_y, r::type::meta,
                    message.outgoing ? r::color::outgoing_meta : r::color::dim, message.time, 60,
                    C2D_AlignRight);
            right -= r::text_width(r::type::meta, message.time) + 6;
        }
        if (message.edited) {
            r::line(right, meta_y, r::type::meta,
                    message.outgoing ? r::color::outgoing_meta : r::color::dim, "edited", 40,
                    C2D_AlignRight);
        }
        if (shows_state_line(message) && y + height - 16 + kFailRow >= content_top &&
            y + height - 16 <= 240) {
            r::line(x + kBubblePad, y + height - 16, r::type::meta, r::color::danger,
                    failure_hint(message), bubble_w - kBubblePad * 2);
        }
    }

    // Fixed chrome belongs to the screen, not to the document.
    stereo::set_layer(stereo::depth::kGlass);
    if (max_scroll > 0.0f) {
        const float track_top = content_top + 2;
        const float track_bottom = 238.0f;
        const float track_height = std::max(0.0f, track_bottom - track_top);
        const float thumb_height = std::max(12.0f, track_height * metrics.viewport / metrics.total);
        const float thumb_y = track_top + (track_height - thumb_height) * (scroll / max_scroll);
        r::rounded(396, track_top, 2, track_height, 1, r::color::faint);
        r::rounded(396, thumb_y, 2, thumb_height, 1, r::color::dim);
    }

    if (unseen_below > 0) {
        // D-pad Right jumps here. That was one of six things the old prose
        // footer tried to say at once, on every screen, whether or not
        // anything was waiting below; it belongs on the pill that means it.
        const std::string label = "New messages (" + std::to_string(unseen_below) + ")";
        const float key_w = r::text_width(r::type::meta, "Right") + 10;
        const float w = r::text_width(r::type::meta, label) + key_w + 44;
        const float left = 200 - w / 2;
        r::rounded(left, 210, w, 22, 11, r::color::blue, 0.6f);
        r::rounded(left + 8, 213, key_w, 16, 8, C2D_Color32(255, 255, 255, 56), 0.62f);
        // Font runs have a fixed depth of 0.5. Paint the label after the
        // raised badge, then restore Citro2D's normal render state.
        C2D_Flush();
        C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
        r::centered(left + 8 + key_w / 2, 215, r::type::meta, r::color::white, "Right", key_w - 2);
        r::line(left + key_w + 16, 214, r::type::meta, r::color::white, label,
                w - key_w - 30);
        C2D_Flush();
        C2D_Prepare();
        r::icon(r::Icon::Down, 200 + w / 2 - 12, 221, 9, r::color::white, 0, 0.65f);
    }

    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    draw_connection_banner(model, content_top);
    draw_conversation_header(model, dialog);
}

void draw_conversation_bottom(const AppModel& model, std::size_t focused_message,
                              const DraftMap& drafts, const std::string& playback_status,
                              bool status_is_error) {
    r::begin_bottom();
    if (model.selected_dialog >= model.dialogs.size()) return;
    if (focused_message < model.messages.size() && model.messages[focused_message].sponsored) {
        const auto& ad = *model.messages[focused_message].sponsored;
        r::line(12, 8, r::type::meta, r::color::dim, ad.recommended ? "Recommended" : "Sponsored", 296);
        r::line(14, 32, r::type::body, r::color::blue, ad.title, 292);
        r::rounded(12, 64, 296, 36, 8, r::color::blue_dark);
        r::centered(r::surface_width() / 2, 73, r::type::body, r::color::blue,
                    ad.button_text.empty() ? "Open" : ad.button_text, 274);
        r::line(18, 116, r::type::body, r::color::ink, "Sponsor info", 284);
        r::line(18, 152, r::type::body, r::color::ink, "Links and media", 284);
        if (ad.can_report) r::line(18, 188, r::type::body, r::color::danger, "Report ad", 284);
        r::line(12, 222, r::type::meta, r::color::dim, "A: Open   X: Info   B: Back   Pad: Scroll", 296);
        return;
    }
    r::line(112, 8, r::type::meta, r::color::dim, "Drag: scroll", 104);
    r::line(222, 8, r::type::meta, r::color::blue, "Left: Find", 90);

    if (model.active_topic_id > 0) {
        const Dialog& parent = model.dialogs[model.selected_dialog];
        // Both of these are tap targets in handle_history_input: px<95 opens the
    // profile, px>=220 opens search. Only the left one used to be drawn, so
    // half of this row was an invisible button.
    r::line(10, 8, r::type::meta, r::color::blue, "Info", 80);
    r::icon(r::Icon::Search, 268, 14, 7, r::color::blue);
    r::line(310, 8, r::type::meta, r::color::blue, "Find", 60, C2D_AlignRight);
        r::rounded(10, 26, 300, 76, 12, r::color::panel);
        r::circle(36, 56, 18, r::color::blue_dark);
        r::centered(36, 45, r::type::large, r::color::blue, "#", 28);
        r::line(64, 40, r::type::large, r::color::ink,
                model.active_topic_title.empty() ? "Topic" : model.active_topic_title, 230);
        r::line(64, 68, r::type::secondary, r::color::dim, parent.title, 230);
        r::line(12, 112, r::type::secondary,
                playback_status.empty() ? r::color::muted : r::color::danger,
                playback_status.empty() ? (model.connected ? "Messages stay in this topic"
                                                           : "Will send after reconnecting")
                                        : playback_status,
                296);

        r::rounded(10, r::metric::compose_bar_y, 300, r::metric::compose_bar_h, 17,
                   r::color::panel_high);
        const auto draft = drafts.find(draft_storage_key(parent.id, model.active_topic_id));
        if (draft != drafts.end() && !draft->second.text.empty()) {
            r::line(22, r::metric::compose_bar_y + 9, r::type::body, r::color::ink,
                    draft->second.text, 244);
        } else {
            const std::string placeholder =
                model.can_compose
                    ? "Write in topic..."
                    : (model.outbox_recovery_required ? "Unsent messages need recovery"
                                                      : "Topic is read-only");
            r::line(22, r::metric::compose_bar_y + 9, r::type::body, r::color::dim, placeholder,
                    244);
        }
        r::circle(293, r::metric::compose_bar_y + 17, 13,
                  model.can_compose ? r::color::blue : r::color::key);
        r::icon(r::Icon::Send, 294, r::metric::compose_bar_y + 17, 12, r::color::white,
                model.can_compose ? r::color::blue : r::color::key);

        std::string primary_action = model.can_compose ? "Write" : "";
        if (focused_message < model.messages.size()) {
            const Message& focused = model.messages[focused_message];
            if (focused.outgoing &&
                (focused.state == MessageState::Queued || focused.state == MessageState::Failed ||
                 focused.state == MessageState::Unknown)) {
                primary_action = "Recover";
            }
            if (focused.media.kind == MediaKind::Photo) {
                if (focused.media.transfer_state == MediaTransferState::Ready &&
                    media_file_available(focused.media.local_path)) {
                    primary_action = "Open";
                } else if (focused.media.transfer_state == MediaTransferState::Downloading ||
                           focused.media.transfer_state == MediaTransferState::Queued) {
                    primary_action = "Loading";
                } else {
                    primary_action = focused.media.transfer_state == MediaTransferState::Failed
                                         ? "Retry"
                                         : "Download";
                }
            } else if (focused.media.kind == MediaKind::Voice) {
                if (audio_file_available(focused.media.local_path)) {
                    primary_action = "Play";
                } else if (focused.media.transfer_state == MediaTransferState::Downloading ||
                           focused.media.transfer_state == MediaTransferState::Queued) {
                    primary_action = "Loading";
                } else {
                    primary_action = focused.media.transfer_state == MediaTransferState::Failed
                                         ? "Retry"
                                         : "Download";
                }
            } else if (focused.media.kind == MediaKind::Sticker &&
                       focused.media.transfer_state != MediaTransferState::Ready) {
                primary_action =
                    focused.media.transfer_state == MediaTransferState::Downloading ||
                            focused.media.transfer_state == MediaTransferState::Queued
                        ? "Loading"
                        : (focused.media.transfer_state == MediaTransferState::Failed ? "Retry"
                                                                                      : "Download");
            }
        }

        const bool has_message = focused_message < model.messages.size();
        draw_reader_footer(
            primary_action, "Topics",
            model.can_compose && has_message && model.messages[focused_message].id > 0,
            has_message && (model.can_react || model.can_forward ||
                            (message_has_spoiler(model.messages[focused_message]) ||
                             message_has_collapsed_quote(model.messages[focused_message])) ||
                            !message_links(model.messages[focused_message]).empty()));
        return;
    }

    // Both of these are tap targets in handle_history_input: px<95 opens the
    // profile, px>=220 opens search. Only the left one used to be drawn, so
    // half of this row was an invisible button.
    r::line(10, 8, r::type::meta, r::color::blue, "Info", 80);
    r::icon(r::Icon::Search, 268, 14, 7, r::color::blue);
    r::line(310, 8, r::type::meta, r::color::blue, "Find", 60, C2D_AlignRight);
    const std::size_t first =
        r::page_first(model.selected_dialog, model.dialogs.size(), r::metric::switcher_rows);
    for (std::size_t row = 0; row < r::metric::switcher_rows && first + row < model.dialogs.size();
         ++row) {
        const std::size_t index = first + row;
        const Dialog& dialog = model.dialogs[index];
        const float y = r::metric::switcher_top + row * r::metric::switcher_row;
        const bool active = index == model.selected_dialog;
        if (active) {
            r::rounded(10, y, 300, 30, 8, r::color::panel_high);
        }
        if (dialog.kind == DialogKind::Saved) {
            r::avatar_saved(29, y + 15, 11);
        } else {
            r::dialog_avatar(model, dialog, 29, y + 15, 11);
        }
        r::line(48, y + 7, r::type::body, active ? r::color::ink : r::color::muted, dialog.title,
                224);
        const auto draft = drafts.find(dialog.id);
        if (dialog.preview_state == MessageState::Failed) {
            r::line(302, y + 8, r::type::meta, r::color::danger, "!", 12, C2D_AlignRight);
        } else if (dialog.preview_state == MessageState::Sending ||
                   dialog.preview_state == MessageState::Unknown) {
            r::icon(r::Icon::Clock, 297, y + 15, 10, r::color::warning);
        } else if (dialog.unread > 0) {
            const std::string unread = dialog.unread > 99 ? "99+" : std::to_string(dialog.unread);
            const float badge_w = std::max(16.0f, r::text_width(r::type::meta, unread) + 8.0f);
            r::badge(302 - badge_w, y + 6, badge_w, 18, 9, r::color::blue,
                     r::color::white, unread);
        } else if (draft != drafts.end() && !draft->second.text.empty()) {
            r::icon(r::Icon::Pencil, 297, y + 15, 10, r::color::warning);
        } else if (!dialog.writable) {
            r::icon(r::Icon::Lock, 297, y + 15, 10, r::color::dim);
        }
    }

    r::rounded(10, r::metric::compose_bar_y, 300, r::metric::compose_bar_h, 17,
               r::color::panel_high);
    const auto draft = drafts.find(model.dialogs[model.selected_dialog].id);
    if (!playback_status.empty()) {
        r::line(22, r::metric::compose_bar_y + 9, r::type::meta,
                status_is_error ? r::color::danger : r::color::muted, playback_status, 244);
    } else if (draft != drafts.end() && !draft->second.text.empty()) {
        r::line(22, r::metric::compose_bar_y + 9, r::type::body, r::color::ink, draft->second.text,
                244);
    } else if (!model.compose_draft.empty() && model.can_compose) {
        r::line(22, r::metric::compose_bar_y + 9, r::type::body, r::color::ink, model.compose_draft,
                244);
    } else {
        std::string placeholder = "Write a message...";
        if (!model.can_compose) {
            placeholder = model.outbox_recovery_required ? "Unsent messages need recovery"
                          : !model.connected ? "Read-only while offline"
                                             : (!model.dialogs[model.selected_dialog].writable
                                                    ? "Read-only channel"
                                                    : "Please wait...");
        }
        r::line(22, r::metric::compose_bar_y + 9, r::type::body, r::color::dim, placeholder, 244);
    }
    r::circle(293, r::metric::compose_bar_y + 17, 13,
              model.can_compose ? r::color::blue : r::color::key);
    r::icon(r::Icon::Send, 294, r::metric::compose_bar_y + 17, 12, r::color::white,
            model.can_compose ? r::color::blue : r::color::key);

    const bool voice_ready = focused_message < model.messages.size() &&
                             model.messages[focused_message].media.kind == MediaKind::Voice &&
                             audio_file_available(model.messages[focused_message].media.local_path);
    const bool focused_voice = focused_message < model.messages.size() &&
                               model.messages[focused_message].media.kind == MediaKind::Voice;
    std::string primary_action = model.can_compose ? "Write" : "";
    if (focused_message < model.messages.size()) {
        const Message& focused = model.messages[focused_message];
        if (focused.media.kind == MediaKind::Photo) {
            switch (focused.media.transfer_state) {
                case MediaTransferState::Ready:
                    primary_action =
                        media_file_available(focused.media.local_path) ? "Open" : "Download";
                    break;
                case MediaTransferState::Queued:
                    primary_action = "Queued";
                    break;
                case MediaTransferState::Preparing:
                    primary_action = "Preparing";
                    break;
                case MediaTransferState::Uploading:
                    primary_action = "Uploading";
                    break;
                case MediaTransferState::Paused:
                    primary_action = "Paused";
                    break;
                case MediaTransferState::Downloading:
                    primary_action = "Loading";
                    break;
                case MediaTransferState::Failed:
                    primary_action = "Retry";
                    break;
                case MediaTransferState::Remote:
                    primary_action = "Download";
                    break;
            }
        } else if (focused_voice) {
            if (voice_ready) {
                primary_action = "Play";
            } else {
                switch (focused.media.transfer_state) {
                    case MediaTransferState::Failed:
                        primary_action = "Retry";
                        break;
                    case MediaTransferState::Queued:
                        primary_action = "Queued";
                        break;
                    case MediaTransferState::Downloading:
                        primary_action = "Loading";
                        break;
                    case MediaTransferState::Remote:
                    case MediaTransferState::Ready:
                        primary_action = "Download";
                        break;
                    case MediaTransferState::Preparing:
                    case MediaTransferState::Uploading:
                    case MediaTransferState::Paused:
                        primary_action = "Wait";
                        break;
                }
            }
        }
    }
    const bool can_manage = model.can_compose && focused_message < model.messages.size() &&
                            model.messages[focused_message].outgoing &&
                            model.messages[focused_message].state == MessageState::Confirmed &&
                            !model.messages[focused_message].service &&
                            model.messages[focused_message].media.kind == MediaKind::None &&
                            !model.messages[focused_message].text.empty() &&
                            model.messages[focused_message].id > 0;
    bool has_forward_target = false;
    for (std::size_t index = 0; index < model.dialogs.size(); ++index) {
        if (index != model.selected_dialog && model.dialogs[index].writable) {
            has_forward_target = true;
            break;
        }
    }
    const bool can_forward = model.can_forward && focused_message < model.messages.size() &&
                             model.messages[focused_message].state == MessageState::Confirmed &&
                             !model.messages[focused_message].service &&
                             !model.messages[focused_message].no_forwards &&
                             model.messages[focused_message].id > 0 && has_forward_target;
    const bool can_react = model.can_react && focused_message < model.messages.size() &&
                           model.messages[focused_message].state == MessageState::Confirmed &&
                           !model.messages[focused_message].service &&
                           model.messages[focused_message].id > 0;
    const bool can_open_link = focused_message < model.messages.size() &&
                               !message_links(model.messages[focused_message]).empty();
    if (can_manage) primary_action = "Actions";
    const bool can_reply = model.can_compose && focused_message < model.messages.size() &&
                           model.messages[focused_message].id > 0;
    draw_reader_footer(primary_action, "Back", can_reply,
                       can_open_link || can_react || can_forward || can_manage ||
                           (focused_message < model.messages.size() &&
                            (message_has_spoiler(model.messages[focused_message]) ||
                             message_has_collapsed_quote(model.messages[focused_message]))));
}

void draw_photo_viewer_top(const AppModel& model, const Message& message, PhotoViewport& viewport) {
    r::begin_top();
    if (message.media.ttl_seconds != 0) {
        r::centered(r::surface_width() / 2, 108, r::type::body, r::color::dim,
                    "Self-destructing media", 360);
        r::centered(r::surface_width() / 2, 132, r::type::secondary, r::color::dim,
                    "Open on your phone", 360);
        return;
    }
    const u32 gallery = C2D_Color32(10, 11, 14, 255);
    r::rect(0, 0, 400, 240, gallery);
    const std::string title = model.selected_dialog < model.dialogs.size()
                                  ? model.dialogs[model.selected_dialog].title
                                  : std::string("Photo");
    r::line(10, 5, r::type::meta, r::color::white, title, 310);
    if (!message.time.empty()) {
        r::line((r::surface_width() - 10), 5, r::type::meta, r::color::muted, message.time, 60, C2D_AlignRight);
    }
    if (!draw_media_full(message, 4, 22, 392, 214, &viewport)) {
        const bool loading = media_full_loading();
        r::icon(r::Icon::Picture, 200, 106, 34, r::color::dim, gallery);
        r::centered(r::surface_width() / 2, 133, r::type::secondary, r::color::muted,
                    loading ? "Opening photo" : "This photo could not be opened", 240);
        // Decoding a full photo is seconds of nothing on a cold cache; a still
        // "Opening photo" is indistinguishable from a hung screen.
        if (loading) r::waiting_dots(200, 162, r::color::blue);
    }
}

void draw_photo_viewer_bottom(const Message& message, const PhotoViewport& viewport) {
    r::begin_bottom();
    const std::string author =
        message.outgoing ? std::string("You")
                         : (message.author.empty() ? std::string("Photo") : message.author);
    r::line(14, 10, r::type::title, r::color::ink, author, 226);
    const int percent = static_cast<int>(viewport.zoom() * 100 + 0.5f);
    const bool zoomed = viewport.zoom() > 1.01f;
    r::line(306, 12, r::type::secondary, zoomed ? r::color::blue : r::color::dim,
            std::to_string(percent) + "%", 65, C2D_AlignRight);
    const auto caption = r::wrap(spoiler_safe_text(message), r::type::body, 288, 2);
    for (std::size_t i = 0; i < caption.size(); ++i)
        r::line(14, 32 + i * 16, r::type::body, r::color::ink, caption[i], 288);
    // The pad used to carry three stacked sentences that between them named
    // every key on the screen, and under them three 25-px chips that named
    // the same three keys again. One sentence on a surface that looks like a
    // surface, and real buttons that carry their own key, say it once.
    r::outlined(12, 68, 296, 94, 8, r::color::border, r::color::panel_high, 1);
    r::centered(r::surface_width() / 2, 102, r::type::body, r::color::ink, "Drag to move the photo", 270);
    r::centered(r::surface_width() / 2, 122, r::type::secondary, r::color::dim,
                zoomed ? "Circle Pad and D-pad move it too" : "Zoom in first to move it", 270);
    struct ZoomKey { const char* key; const char* label; bool live; };
    const ZoomKey keys[3] = {{"L", "Out", zoomed},
                             {"X", "Fit", zoomed},
                             {"R", "In", viewport.zoom() < 7.99f}};
    for (int i = 0; i < 3; ++i) {
        r::action_button(12 + i * 102.0f, 170, 96, 40, 10,
                         keys[i].live ? r::color::key : r::color::panel,
                         keys[i].live ? r::color::ink : r::color::faint,
                         keys[i].key, keys[i].label);
    }
    r::footer();
    float x = r::key_hint(8, "B", "Back");
    x = r::key_hint(x, "Y", "Reload");
    r::key_hint(x, "Pad", "Move");
}

void draw_recovery_bottom(const Message& message, std::size_t choice) {
    r::begin_bottom();
    const bool attachment = message.media.kind == MediaKind::Photo ||
                            message.media.kind == MediaKind::File ||
                            message.media.kind == MediaKind::Voice;
    const bool uploading =
        attachment && message.media.transfer_state == MediaTransferState::Uploading;
    const bool preparing =
        attachment && message.media.transfer_state == MediaTransferState::Preparing;
    const bool unknown = message.state == MessageState::Unknown;
    const bool forwarding = message.forwarded;
    r::line(16, 11, r::type::secondary, r::color::dim,
            preparing ? "This attachment is being prepared."
                      : (uploading ? "This upload is in progress."
                                   : (unknown ? "Delivery could not be confirmed."
                                              : "This message wasn't sent.")),
            292);

    constexpr const char* text_labels[] = {"Send again", "Edit message", "Delete"};
    constexpr r::Icon text_icons[] = {r::Icon::Refresh, r::Icon::Pencil, r::Icon::Cross};
    constexpr const char* attachment_labels[] = {"Retry", "Cancel upload"};
    constexpr r::Icon attachment_icons[] = {r::Icon::Refresh, r::Icon::Cross};
    constexpr const char* forward_labels[] = {"Send again", "Delete"};
    constexpr r::Icon forward_icons[] = {r::Icon::Refresh, r::Icon::Cross};
    const std::size_t option_count = (attachment || forwarding) ? 2 : 3;
    for (std::size_t index = 0; index < option_count; ++index) {
        const float y = 34 + index * 46.0f;
        const bool selected = index == choice;
        r::rounded(12, y, 296, 40, 20, selected ? r::color::blue : r::color::panel_high);
        r::icon(attachment ? attachment_icons[index]
                           : (forwarding ? forward_icons[index] : text_icons[index]),
                32, y + 20, 13, selected ? r::color::white : r::color::ink,
                selected ? r::color::blue : r::color::panel_high);
        r::line(47, y + 12, r::type::body, selected ? r::color::white : r::color::ink,
                attachment ? ((uploading || preparing) && index == 0
                                  ? (preparing ? "Keep preparing" : "Keep uploading")
                                  : attachment_labels[index])
                           : (forwarding ? forward_labels[index] : text_labels[index]),
                240);
    }
    if (unknown) {
        r::line(16, 176, r::type::meta, r::color::dim, "Sending again cannot create a duplicate.",
                292);
    }

    r::footer();
    float x = r::key_hint(8, "A", "Choose");
    r::key_hint(x, "B", "Back");
}

}  // namespace tg3ds::ui
