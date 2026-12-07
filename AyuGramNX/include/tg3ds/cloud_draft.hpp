#pragma once
#include "tg3ds/ui/draft_editor.hpp"
#include <vector>

namespace tg3ds {
struct CloudDraftValue {
    ui::DraftState state;
    bool no_webpage = false;
    bool supported = true;
};
inline bool same_draft(const CloudDraftValue& a, const CloudDraftValue& b) {
    return a.supported == b.supported && a.no_webpage == b.no_webpage &&
        a.state.text == b.state.text && a.state.entities == b.state.entities &&
        a.state.reply_to_message_id == b.state.reply_to_message_id;
}
struct CloudDraftRecord {
    std::int64_t dialog_id = 0;
    std::int32_t topic_id = 0;
    CloudDraftValue local, base, remote;
    bool registered = false; // Local v4 draft has been reconciled at least once.
    bool known = false;
    bool dirty = false;
    bool conflict = false;
    bool editing = false; // Ephemeral; never restored after a restart.
    std::uint64_t revision = 0;
};
// Three-way merge. An active editor owns its visible text until it closes.
inline void reconcile_draft(CloudDraftRecord& r) {
    if (!r.known) return;
    if (!r.remote.supported) { r.conflict = true; return; }
    if (same_draft(r.local, r.remote)) {
        r.base = r.remote; r.dirty = false; r.conflict = false;
    } else if (same_draft(r.local, r.base) && !r.editing) {
        r.local = r.base = r.remote; r.dirty = false; r.conflict = false;
    } else {
        r.dirty = !same_draft(r.local, r.base);
        r.conflict = !same_draft(r.remote, r.base);
    }
}
inline void receive_draft(CloudDraftRecord& r, const CloudDraftValue& remote) {
    r.remote = remote;
    if (!r.known) {
        // Legacy/local offline edits have no server base. Never assume they
        // may overwrite a different cloud draft on the first connection.
        r.known = true;
        if (r.local.state.text.empty() && r.local.state.reply_to_message_id == 0 && !r.dirty && !r.editing)
            r.local = r.base = remote;
        else if (remote.state.text.empty() && remote.state.reply_to_message_id == 0 && remote.supported)
            r.base = remote;
    }
    reconcile_draft(r); ++r.revision;
}
enum class CloudDraftLoadStatus { Missing, Loaded, ForeignAccount, Unreadable };
bool load_cloud_drafts(const std::string& path, std::int64_t account,
    std::vector<CloudDraftRecord>& records, CloudDraftLoadStatus* status = nullptr);
bool save_cloud_drafts(const std::string& path, std::int64_t account, const std::vector<CloudDraftRecord>& records);
bool clear_cloud_drafts(const std::string& path);
} // namespace tg3ds
