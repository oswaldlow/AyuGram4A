# Host harness: compile production geometry/cache methods unchanged, replacing
# only platform glyph/media measurement. Full rendering is tested natively.
from pathlib import Path
root=Path(__file__).resolve().parents[1]
s=(root/'source/ui/conversation_view.cpp').read_text()
pieces=[s[s.index('constexpr float kLargeEmojiSize'):s.index('std::string human_error')],s[s.index('float rich_text_width_adapter'):s.index('void draw_reader_footer')],s[s.index('float content_top_for_model'):s.index('void draw_rich_line')]]
font=(root/'source/ui/fonts.cpp').read_text()
classifier=font[font.index('bool is_single_display_emoji'):font.index('bool draw_large_emoji')]
api=s[s.index('const std::vector<RichTextLine>& MessageLayoutCache::lines'):s.index('void draw_conversation_top')]
out='''#include "tg3ds/ui/conversation_view.hpp"
#include "tg3ds/ui/unicode.hpp"
#include "tg3ds/ui/emoji_pack.hpp"
#include <algorithm>
#include <limits>
namespace tg3ds::ui {
extern std::size_t measure_calls;
namespace render {
namespace metric { constexpr float bubble_line=16,chat_header=25; }
namespace type { constexpr float body=.67f; }
float text_width(float,const std::string& s) {++measure_calls;return float(s.size()*6);}
float styled_text_width(float v,const std::string& s,std::uint16_t){return text_width(v,s);}
}
namespace r=render;
EmojiPack g_twemoji_pack;
const bool loaded_pack = g_twemoji_pack.load(TG3DS_EMOJI_PACK_PATH);
'''+classifier+'''
float media_preview_height(const Message& m,float){return m.media.height>0?float(m.media.height):80;}
namespace {
'''+''.join(pieces)+'\n}\n'+api+'\n}\n'
target=root/'build-host/conversation-layout/metrics-production.cpp'
target.parent.mkdir(parents=True,exist_ok=True)
target.write_text(out)
