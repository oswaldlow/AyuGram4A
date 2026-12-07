#include "tg3ds/ui/fonts.hpp"
#include "tg3ds/ui/media_cpu.hpp"
#include "tg3ds/ui/rich_text.hpp"
#include "gui.hpp"
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
#include <fstream>
#include <filesystem>
#include <unistd.h>
C2D_Font Font=nullptr;CFG_Region loadedSystemFont=CFG_REGION_USA;
std::size_t test_gpu_bytes=0,test_gpu_peak=0,test_glyphs=0,test_peak_glyphs=0;
unsigned test_gpu_uploads=0,test_gpu_deletes=0,test_parses=0,test_optimizes=0,test_draws=0,test_buffers=0;
bool test_gpu_fail=false,test_fail_next_buffer=false;
int test_image_failures=0;
std::vector<TestDraw> test_commands;
std::vector<std::array<float,11>> test_images;
namespace Gui {
int loadFont(C2D_Font& f,const char* path){static unsigned id=0;f=new FakeFont;f->id=++id;if(std::strstr(path,"ui-11"))f->storage.cellHeight=11;return 0;}
int unloadFont(C2D_Font f){delete f;return 0;}
void DrawString(float x,float y,float size,u32 color,const std::string& text,int,int,C2D_Font f,int flags){
 auto buffer=C2D_TextBufNew(text.size());C2D_Text t;C2D_TextFontParse(&t,f?f:Font,buffer,text.c_str());C2D_TextOptimize(&t);
 if(!f&&(loadedSystemFont==CFG_REGION_CHN||loadedSystemFont==CFG_REGION_KOR||loadedSystemFont==CFG_REGION_TWN))y+=3*size;
 C2D_DrawText(&t,C2D_WithColor|flags,x,y,0.5f,size,size,color);C2D_TextBufDelete(buffer);
}
}
namespace tg3ds::ui {
void set_text_preparation_cache_enabled(bool);
bool pending_decode=false;int requested_dimension=0;std::string requested_path;
std::uint64_t submit_media_cpu_job(MediaCpuJob job){assert(job.kind==MediaCpuKind::DecodeImageFileRange);requested_path=job.path;requested_dimension=job.dimension;pending_decode=true;return 1;}
bool take_media_cpu_result(std::uint64_t token,MediaCpuResult& result){if(!token||!pending_decode)return false;pending_decode=false;result.ok=true;result.image.width=result.image.height=22;result.image.texture_width=result.image.texture_height=32;result.image.pixels.resize(1024);return true;}
void cancel_media_cpu_job(std::uint64_t){}
}
using namespace tg3ds::ui;
bool same(const TestDraw& a,const TestDraw& b){return a.text==b.text&&a.font==b.font&&a.x==b.x&&a.y==b.y&&a.z==b.z&&a.sx==b.sx&&a.sy==b.sy&&a.color==b.color&&a.flags==b.flags;}
int main(){
 char tmp[]="/tmp/tg3ds-font-cache.XXXXXX";assert(mkdtemp(tmp));auto original=std::filesystem::current_path();std::filesystem::current_path(tmp);
 std::filesystem::create_directory("romfs:");std::vector<char> pixels(512*512*4);for(int i=0;i<2;++i){std::ofstream f("romfs:/emoji-color-atlas-"+std::to_string(i)+".rgba8",std::ios::binary);f.write(pixels.data(),pixels.size());}
 // One modern packed emoji: only the checked index matters to this test;
 // the controlled worker above supplies a decoded image asynchronously.
 std::vector<unsigned char> pack(88);const char magic[]={'T','G','3','E','M','J','1',0};std::copy(magic,magic+8,pack.begin());
 const auto word=[&](unsigned offset,unsigned value){for(unsigned i=0;i<4;++i)pack[offset+i]=value>>(i*8);};
 word(8,1);word(12,1);word(16,9);word(20,48);word(24,80);word(32,0x1fae8);pack[68]=1;word(72,80);word(76,8);
 {std::ofstream file("romfs:/twemoji-17.pack",std::ios::binary);file.write(reinterpret_cast<const char*>(pack.data()),pack.size());}
 FakeFont system;system.id=20;Font=&system;assert(init_content_font());
 const std::vector<std::string> cases={"Plain ASCII","first\nsecond\n","   ","\n",u8"Кириллица Türkçe",u8"latin 日本語 한글 中文 end",u8"A😀Z ❤️ 1️⃣",u8"L🫨R",std::string("bad\xff\xe0",5),"",std::string(1100,'W')};
 for(auto region:{CFG_REGION_USA,CFG_REGION_CHN,CFG_REGION_KOR,CFG_REGION_TWN})for(float size:{0.61f,11.0f/18.0f,0.8f})for(std::uint16_t style:{std::uint16_t(0),std::uint16_t(TextBold),std::uint16_t(TextItalic),std::uint16_t(TextBold|TextItalic),std::uint16_t(TextMono)})for(int flags:{0,C2D_AlignCenter,C2D_AlignRight})for(const auto& text:cases){
  loadedSystemFont=region;set_text_preparation_cache_enabled(false);const auto expected_width=measure_styled_text(size,text,style);test_commands.clear();test_images.clear();draw_styled_text(100.2f,22.4f,size,0x12345678,text,style,flags);const auto expected=test_commands;const auto expected_images=test_images;
  set_text_preparation_cache_enabled(true);assert(measure_styled_text(size,text,style)==expected_width);test_commands.clear();test_images.clear();draw_styled_text(100.2f,22.4f,size,0x12345678,text,style,flags);assert(test_commands.size()==expected.size());if(test_images!=expected_images){std::cerr<<"image mismatch text="<<text<<" size="<<size<<" style="<<style<<" flags="<<flags<<" counts="<<expected_images.size()<<"/"<<test_images.size()<<"\n";for(const auto& image:expected_images){for(float f:image)std::cerr<<f<<",";std::cerr<<"\n";}for(const auto& image:test_images){for(float f:image)std::cerr<<f<<",";std::cerr<<"\n";}assert(false);}for(std::size_t i=0;i<expected.size();++i)assert(same(expected[i],test_commands[i]));
  test_commands.clear();test_images.clear();draw_styled_text(100.2f,22.4f,size,0x12345678,text,style,flags);for(std::size_t i=0;i<expected.size();++i)assert(same(expected[i],test_commands[i]));
 }
 // Atlas failures must use the original glyph/component fallback exactly,
 // including the cursor after mixed ordinary text and multicodepoint emoji.
 for(int failures:{1,-1})for(const auto& text:{std::string(u8"before 😀 after"),std::string(u8"before ❤️ 1️⃣ after")}) {
  set_text_preparation_cache_enabled(false);test_image_failures=failures;test_commands.clear();test_images.clear();draw_text(31.4f,15.6f,.61f,8,text,C2D_AlignRight);const auto expected=test_commands;const auto images=test_images;
  set_text_preparation_cache_enabled(true);test_image_failures=failures;test_commands.clear();test_images.clear();draw_text(31.4f,15.6f,.61f,8,text,C2D_AlignRight);assert(test_images==images&&test_commands.size()==expected.size());for(std::size_t i=0;i<expected.size();++i)assert(same(expected[i],test_commands[i]));
  test_image_failures=failures;test_commands.clear();test_images.clear();draw_text(31.4f,15.6f,.61f,8,text,C2D_AlignRight);assert(test_images==images&&test_commands.size()==expected.size());for(std::size_t i=0;i<expected.size();++i)assert(same(expected[i],test_commands[i]));
 }
 test_image_failures=0;
 set_text_preparation_cache_enabled(true);const auto packed=std::string(u8"L🫨R");
 test_images.clear();draw_text(0,0,.7f,0,packed);assert(test_images.empty());const auto packed_parses=test_parses;const auto packed_width=measure_text(.7f,packed);
 pump_content_font();pump_content_font();test_images.clear();draw_text(0,0,.7f,0,packed);assert(test_images.size()==1&&test_parses==packed_parses&&measure_text(.7f,packed)==packed_width);
 assert(is_single_display_emoji(u8"🫨")&&!is_single_display_emoji(u8"🫨🫨")&&!is_single_display_emoji("1"));
 test_images.clear();assert(!draw_large_emoji(u8"🫨",8,20,120));
 pump_content_font();assert(requested_dimension==72);pump_content_font();
 assert(draw_large_emoji(u8"🫨",8,20,120));assert(!test_images.empty());
 assert(!draw_large_emoji(u8"🫨🫨",8,20,120));
 set_text_preparation_cache_enabled(true);std::vector<std::string> visible;for(int i=0;i<100;++i)visible.push_back(u8"Visible строка 日本語 "+std::to_string(i));
 for(const auto& text:visible){measure_text(.7f,text);draw_text(4,4,.7f,0,text);}const auto parses=test_parses,optimizes=test_optimizes;
 for(int frame=0;frame<100;++frame)for(const auto& text:visible){measure_text(.7f,text);draw_text(frame,4,.7f,frame,text);}
 assert(test_parses==parses&&test_optimizes==optimizes);assert(test_glyphs<=8192+8);
 for(int i=0;i<2000;++i)draw_text(0,0,.7f,0,std::string(200,'x')+std::to_string(i));assert(test_glyphs<=8192+8);
 // Private parse-buffer allocation failure falls back to the established
 // draw path without retaining partially built operations.
 set_text_preparation_cache_enabled(false);test_commands.clear();draw_text(7,9,.7f,10,"allocation fallback");const auto fallback=test_commands;
 set_text_preparation_cache_enabled(true);test_fail_next_buffer=true;test_commands.clear();draw_text(7,9,.7f,10,"allocation fallback");assert(!test_fail_next_buffer&&test_commands.size()==fallback.size());for(std::size_t i=0;i<fallback.size();++i)assert(same(fallback[i],test_commands[i]));
 exit_content_font();assert(test_buffers==0&&test_glyphs==0&&test_gpu_bytes==0);{std::ofstream f("romfs:/emoji-apple.pack",std::ios::binary);f.write(reinterpret_cast<const char*>(pack.data()),pack.size());}
 assert(init_content_font());draw_text(0,0,.7f,0,"font reload");
 assert(!draw_large_emoji(u8"🫨",0,0,120));pump_content_font();assert(requested_path=="romfs:/emoji-apple.pack");pump_content_font();assert(draw_large_emoji(u8"🫨",0,0,120));
 exit_content_font();assert(test_buffers==0);
 std::filesystem::current_path(original);std::filesystem::remove_all(tmp);
 std::cout<<"font cache: exact uncached/cached text commands across styles, sizes, regions, malformed UTF8/CJK/emoji; 100 visible strings x100 frames zero parses; bounded eviction and font teardown passed\n";
}
