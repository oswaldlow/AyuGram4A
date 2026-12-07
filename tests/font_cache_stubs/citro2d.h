#pragma once
#include "3ds.h"
#include <cassert>
#include <cstddef>
#include <array>
#include <vector>
extern std::vector<std::array<float,11>> test_images;
struct C3D_Tex {std::size_t bytes=0;bool live=false;};
struct Tex3DS_SubTexture {u16 width,height;float left,top,right,bottom;};
struct C2D_Image {C3D_Tex* tex;const Tex3DS_SubTexture* sub;};
constexpr int GPU_RGBA8=0,GPU_LINEAR=0,GPU_CLAMP_TO_EDGE=0;
extern std::size_t test_gpu_bytes,test_gpu_peak;
extern unsigned test_gpu_uploads,test_gpu_deletes;
extern bool test_gpu_fail;
extern int test_image_failures;
inline bool C3D_TexInit(C3D_Tex* t,u16 w,u16 h,int){assert(!t->live);if(test_gpu_fail)return false;t->live=true;t->bytes=std::size_t(w)*h*4;test_gpu_bytes+=t->bytes;if(test_gpu_bytes>test_gpu_peak)test_gpu_peak=test_gpu_bytes;return true;}
inline void C3D_TexDelete(C3D_Tex* t){assert(t->live);++test_gpu_deletes;test_gpu_bytes-=t->bytes;t->live=false;}
inline void C3D_TexSetFilter(C3D_Tex*,int,int){}
inline void C3D_TexSetWrap(C3D_Tex*,int,int){}
inline void C3D_TexUpload(C3D_Tex* t,const void*){assert(t->live);++test_gpu_uploads;}
inline void C3D_TexFlush(C3D_Tex*){}
inline bool C2D_DrawImageAt(C2D_Image i,float x,float y,float z,const void*,float sx,float sy){assert(i.tex->live);if(test_image_failures){if(test_image_failures>0)--test_image_failures;return false;}test_images.push_back({x,y,z,sx,sy,float(i.sub->width),float(i.sub->height),i.sub->left,i.sub->top,i.sub->right,i.sub->bottom});return true;}
#include <string>
#include <vector>
#include <cstdarg>
struct FakeTglp{float cellHeight=18;};
struct FakeFont{FakeTglp storage;FakeTglp* tglp=&storage;unsigned id=0;unsigned char ascent=21;};
using C2D_Font=FakeFont*;
struct FakeBuffer{std::size_t capacity=0;};
using C2D_TextBuf=FakeBuffer*;
struct C2D_Text{std::string text;C2D_Font font=nullptr;C2D_TextBuf buffer=nullptr;};
constexpr int GPU_NEAREST=1,C2D_AlignMask=3,C2D_AlignRight=1,C2D_AlignCenter=2,C2D_WithColor=4;
extern unsigned test_parses,test_optimizes,test_draws,test_buffers;
extern bool test_fail_next_buffer;
extern std::size_t test_glyphs,test_peak_glyphs;
struct TestDraw{std::string text;unsigned font;float x,y,z,sx,sy;u32 color;int flags;};
extern std::vector<TestDraw> test_commands;
inline const FakeFont* C2D_FontGetInfo(C2D_Font f){return f;}
inline void C2D_FontSetFilter(C2D_Font,int,int){}
inline C2D_TextBuf C2D_TextBufNew(std::size_t n){if(test_fail_next_buffer){test_fail_next_buffer=false;return nullptr;}++test_buffers;test_glyphs+=n;test_peak_glyphs=std::max(test_peak_glyphs,test_glyphs);return new FakeBuffer{n};}
inline void C2D_TextBufDelete(C2D_TextBuf b){--test_buffers;test_glyphs-=b->capacity;delete b;}
inline void C2D_TextBufClear(C2D_TextBuf){}
inline void C2D_TextFontParse(C2D_Text* t,C2D_Font f,C2D_TextBuf b,const char* s){++test_parses;*t={s,f,b};}
inline void C2D_TextOptimize(C2D_Text*){++test_optimizes;}
inline void C2D_TextGetDimensions(C2D_Text* t,float,float,float* w,float* h){*w=(t->font->id+5)*float(t->text.size());*h=18;}
inline void C2D_DrawText(const C2D_Text* t,int flags,float x,float y,float z,float sx,float sy,u32 color){++test_draws;assert(t->buffer);test_commands.push_back({t->text,t->font->id,x,y,z,sx,sy,color,flags});}
