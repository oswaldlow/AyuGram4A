#include "tg3ds/model.hpp"

namespace tg3ds {

bool dialog_in_section(DialogKind kind, DialogSection section) {
    switch (section) {
        case DialogSection::All: return true;
        case DialogSection::Private:
            return kind == DialogKind::Direct || kind == DialogKind::Saved;
        case DialogSection::Groups: return kind == DialogKind::Group;
        case DialogSection::Channels: return kind == DialogKind::Channel;
    }
    return false;
}

const char* dialog_section_label(DialogSection section) {
    switch (section) {
        case DialogSection::All: return "All";
        case DialogSection::Private: return "Private";
        case DialogSection::Groups: return "Groups";
        case DialogSection::Channels: return "Channels";
    }
    return "All";
}

AppModel make_initial_model() {
    AppModel model;
    model.phase = AppPhase::Starting;
    model.status = "Starting Telegram";
    model.detail = "Preparing your chats";
    return model;
}

std::string fold_contact_search(const std::string& value) {
    std::string folded;
    folded.reserve(value.size());

    for (std::size_t index = 0; index < value.size();) {
        const unsigned char lead = static_cast<unsigned char>(value[index]);
        if (lead >= 'A' && lead <= 'Z') {
            folded.push_back(static_cast<char>(lead - 'A' + 'a'));
            ++index;
            continue;
        }

        if (index + 1 < value.size()) {
            const unsigned char trail =
                static_cast<unsigned char>(value[index + 1]);

            // Cyrillic uppercase А..П maps inside D0, while Р..Я crosses to
            // D1. Treating the whole D0 90..AF range as an in-place offset
            // produces invalid UTF-8 for Р..Я.
            if (lead == 0xD0U && trail >= 0x90U && trail <= 0x9FU) {
                folded.push_back(static_cast<char>(0xD0U));
                folded.push_back(static_cast<char>(trail + 0x20U));
                index += 2;
                continue;
            }
            if (lead == 0xD0U && trail >= 0xA0U && trail <= 0xAFU) {
                folded.push_back(static_cast<char>(0xD1U));
                folded.push_back(static_cast<char>(trail - 0x20U));
                index += 2;
                continue;
            }
            if (lead == 0xD0U && trail == 0x81U) {  // Ё -> ё
                folded.push_back(static_cast<char>(0xD1U));
                folded.push_back(static_cast<char>(0x91U));
                index += 2;
                continue;
            }
            if (lead == 0xC4U && trail == 0xB0U) {  // Turkish İ -> i
                folded.push_back('i');
                index += 2;
                continue;
            }
        }

        folded.push_back(value[index]);
        ++index;
    }

    return folded;
}

bool matches_contact_filter(const std::string& title,
                            const std::string& filter) {
    if (filter.empty()) {
        return true;
    }
    return fold_contact_search(title).find(fold_contact_search(filter)) !=
           std::string::npos;
}

}  // namespace tg3ds
