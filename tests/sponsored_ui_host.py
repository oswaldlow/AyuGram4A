"""Compile actual UI action/scroll methods with platform drawing and IO boundaries.
No emulation of the decisions under test; the product methods are extracted
verbatim, just as conversation_layout_host.py extracts production geometry.
"""
from pathlib import Path
root=Path(__file__).resolve().parents[1]
def method(source, signature):
    a=source.index(signature); b=source.index('{',a); depth=1; end=b+1
    # The selected methods have no braces inside string/comment literals.
    while depth:
        depth += (source[end]=='{')-(source[end]=='}'); end+=1
    return source[a:end]+'\n'
s=(root/'source/ui/telegram_ui.cpp').read_text()
x=(root/'source/ui/telegram_ui_sponsored.cpp').read_text()
x=x.replace(method(x,'void TelegramUi::draw_sponsored_panel() const'), '')
methods=['const Message* TelegramUi::selected_message() const',
'const Message* TelegramUi::media_viewer_message() const',
'std::int64_t TelegramUi::selected_dialog_id() const',
'void TelegramUi::close_link_viewer()',
'bool TelegramUi::take_action(UiAction& action)',
'void TelegramUi::queue(UiAction action)',
'float TelegramUi::effective_conversation_scroll() const',
'void TelegramUi::sync_focus_to_scroll()',
'void TelegramUi::scroll_conversation(float delta)',
'void TelegramUi::select_message(int direction)',
'void TelegramUi::jump_to_latest()',
'void TelegramUi::request_older_messages()',
'bool TelegramUi::selected_message_manageable() const',
'bool TelegramUi::selected_message_editable() const',
'MessageActions TelegramUi::message_actions() const',
'bool TelegramUi::selected_message_forwardable() const',
'bool TelegramUi::selected_message_reactable() const',
'bool TelegramUi::selected_message_has_link() const',
'std::vector<std::size_t> TelegramUi::forward_targets() const']
x += '\n#include <limits>\nnamespace tg3ds::platform { std::int64_t ui_test_time=100; std::int64_t monotonic_time_microseconds(){return ui_test_time;} }\nnamespace tg3ds::ui {\nconstexpr float kScrollEpsilon=0.5f;\n'
x += ''.join(method(s,v) for v in methods)
x += '''
TelegramUi::TelegramUi(const AppModel& model, std::string, std::string) : model_(model) {}
TelegramUi::~TelegramUi() = default;
bool TelegramUi::repeated(u32 down,u32,u32 mask) { return (down & mask) != 0; }
bool is_tgs_mime_type(const std::string& mime) { return mime == "application/x-tgsticker"; }
int audio_stops=0;
void stop_audio_player() { ++audio_stops; }
}
'''
out=root/'build-host/sponsored-ui';out.mkdir(parents=True,exist_ok=True)
(out/'production.cpp').write_text(x)
