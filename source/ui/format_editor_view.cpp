#include <citro2d.h>
#include "tg3ds/ui/format_editor_view.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/rich_text.hpp"
#include "tg3ds/ui/unicode.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include <algorithm>
#include <array>
#include <cmath>
namespace tg3ds::ui {
namespace r=render;
namespace {
constexpr std::array<const char*,12> labels={"Bold","Italic","Underline","Strike","Spoiler","Code","Code block","Quote","Folded quote","Link","Clear styles","Select all"};
constexpr std::array<MessageEntityKind,10> kinds={MessageEntityKind::Bold,MessageEntityKind::Italic,MessageEntityKind::Underline,MessageEntityKind::Strike,MessageEntityKind::Spoiler,MessageEntityKind::Code,MessageEntityKind::Pre,MessageEntityKind::Blockquote,MessageEntityKind::Blockquote,MessageEntityKind::TextUrl};
struct Glyph {std::size_t start,end,row;float x,width;std::string text;};
struct Page {std::vector<Glyph> glyphs;std::size_t first=0,rows=1;float cursor_x=12;std::size_t cursor_row=0;};
Page page(const DraftEditor& editor) {
    Page p;float x=12;std::size_t row=0,index=0;
    for(std::size_t byte=0;byte<editor.text().size();) {
        auto end=utf8_grapheme_end(editor.text(),byte);auto text=editor.text().substr(byte,end-byte);
        auto next=index+utf8_codepoint_count(text);float w=std::min(294.0f,std::max(3.0f,r::text_width(r::type::body,text)));
        if(text!="\n"&&x+w>305){x=12;++row;}
        if(index==editor.cursor()){p.cursor_x=x;p.cursor_row=row;}
        p.glyphs.push_back({index,next,row,x,w,text});
        if(text=="\n"){x=12;++row;}else x+=w;
        index=next;byte=end;
    }
    if(editor.cursor()==index){p.cursor_x=x;p.cursor_row=row;}
    p.rows=row+1;p.first=p.cursor_row>=5?p.cursor_row-4:0;return p;
}
float width(void*,float size,const std::string& text){return r::text_width(size,text);}
float styled(void*,float size,const std::string& text,std::uint16_t style){return r::styled_text_width(size,text,style);}
}
MessageEntityKind format_choice_kind(std::size_t choice){return kinds[std::min<std::size_t>(choice,9)];}
std::size_t format_choice_hit(int x,int y) {
    if(x<6||x>=314||y<106||y>=205)return kFormatChoices;
    const auto col=static_cast<std::size_t>((x-6)/104),row=static_cast<std::size_t>((y-106)/25);
    if(col>=3||row>=4||(x-6)%104>=100||(y-106)%25>=22)return kFormatChoices;
    return row*3+col;
}
std::size_t format_page_start(const DraftEditor& editor){return page(editor).first;}
std::size_t format_text_hit(const DraftEditor& editor,int x,int y,std::size_t first) {
    auto p=page(editor);p.first=std::min(first,p.rows-1);const auto row=p.first+static_cast<std::size_t>(std::clamp((y-28)/15,0,4));
    std::size_t last=editor.character_count();
    for(const auto& g:p.glyphs) {
        if(g.row<row)continue;
        if(g.row>row)return last;
        if(x<g.x+g.width*.5f)return g.start;
        last=g.end;
    }
    return last;
}
void draw_format_editor(const DraftEditor& editor,std::size_t choice,bool choosing_style,const std::string& status,std::size_t first_row) {
    r::begin_top();r::line(12,7,r::type::title,r::color::ink,"Message preview",375);
    r::line(12,30,r::type::meta,r::color::muted,"Spoilers are visible while you edit",375);
    Message m;m.text=editor.text();m.entities=editor.message_entities();
    static RichTextDocumentCache cache;const TextMeasure measure{nullptr,width,styled};
    const auto& lines=cache.lines(0,m,{},0,measure,r::type::body,364,true);
    auto p=page(editor);p.first=std::min(first_row,p.rows-1);
    const auto first=lines.size()>10?std::min(p.first,lines.size()-10):0;
    for(std::size_t i=first;i<lines.size()&&i<first+10;++i) {
        float x=16+lines[i].indent,y=52+(i-first)*17;
        if(lines[i].block_style)r::rect(12,y,376,17,r::color::panel_high);
        for(const auto& run:lines[i].runs) {
            if(run.style&TextSpoiler)r::rect(x,y,std::max(1.0f,run.width),16,r::color::panel_high);
            r::styled_line(x,y,r::type::body,(run.style&TextLink)?r::color::blue:r::color::ink,run.text,run.width+1,run.style);
            if(run.style&TextUnderline)r::rect(x,y+15,run.width,1,r::color::ink);
            if(run.style&TextStrike)r::rect(x,y+9,run.width,1,r::color::ink);
            x+=run.width;
        }
    }
    r::begin_bottom();r::line(8,2,r::type::body,r::color::ink,"Format text",190);
    r::line(312,3,r::type::meta,r::color::muted,std::to_string(editor.selection_end()-editor.selection_start())+" selected",115,C2D_AlignRight);
    // The keys live in the footer with everyone else's; this slot says what
    // the pane is for, or reports the result of the last action.
    r::line(8,16,r::type::tiny,r::color::muted,status.empty()?(choosing_style?"Pick a style for the selected text":"Drag across the text, or hold a direction to extend"):status,304);
    r::rounded(6,27,308,77,4,r::color::panel_high);
    const auto start=editor.selection_start(),end=editor.selection_end();
    for(const auto& g:p.glyphs)if(g.row>=p.first&&g.row<p.first+5) {
        const float y=28+(g.row-p.first)*15;
        const bool selected=g.start<end&&g.end>start;
        if(selected)r::rect(g.x,y,g.width,15,r::color::blue);
        if(g.text!="\n")r::line(g.x,y,r::type::body,selected?r::color::white:r::color::ink,g.text,g.width+1);
    }
    if(p.cursor_row>=p.first&&p.cursor_row<p.first+5)r::rect(p.cursor_x,28+(p.cursor_row-p.first)*15,1,15,r::color::blue);
    for(std::size_t i=0;i<12;++i) {
        const float x=6+(i%3)*104,y=106+(i/3)*25;
        bool active=i<10&&editor.selection_has_format(format_choice_kind(i));
        if(active&&(i==7||i==8))active=std::any_of(editor.entities().begin(),editor.entities().end(),[i](const auto& e){return e.kind==MessageEntityKind::Blockquote&&e.collapsed==(i==8);});
        r::rounded(x,y,100,22,4,choosing_style&&i==choice?r::color::blue:r::color::panel_high);
        r::centered(x+50,y+4,r::type::secondary,choosing_style&&i==choice?r::color::white:(active?r::color::blue:r::color::ink),labels[i],94);
    }
    // This was the last screen writing its keys as one run of plain text
    // inside the footer bar; same chips as everywhere else now.
    r::footer();
    float hint_x=r::key_hint(8,"A",choosing_style?"Apply":"Start");
    hint_x=r::key_hint(hint_x,"B","Done");
    hint_x=r::key_hint(hint_x,"X","All");
    r::key_hint(hint_x,"SELECT",choosing_style?"Text":"Styles");
}
}
