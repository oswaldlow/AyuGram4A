#pragma once
#include "3ds.h"
#include <cassert>
#include <cstddef>
struct C3D_Tex {std::size_t bytes=0;bool live=false;};
struct Tex3DS_SubTexture {u16 width,height;float left,top,right,bottom;};
struct C2D_Image {C3D_Tex* tex;const Tex3DS_SubTexture* sub;};
constexpr int GPU_RGBA8=0,GPU_LINEAR=0,GPU_CLAMP_TO_EDGE=0;
extern std::size_t test_gpu_bytes,test_gpu_peak;
extern unsigned test_gpu_uploads,test_gpu_deletes;
extern bool test_gpu_fail;
inline bool C3D_TexInit(C3D_Tex* t,u16 w,u16 h,int){assert(!t->live);if(test_gpu_fail)return false;t->live=true;t->bytes=std::size_t(w)*h*4;test_gpu_bytes+=t->bytes;if(test_gpu_bytes>test_gpu_peak)test_gpu_peak=test_gpu_bytes;return true;}
inline void C3D_TexDelete(C3D_Tex* t){assert(t->live);++test_gpu_deletes;test_gpu_bytes-=t->bytes;t->live=false;}
inline void C3D_TexSetFilter(C3D_Tex*,int,int){}
inline void C3D_TexSetWrap(C3D_Tex*,int,int){}
inline void C3D_TexUpload(C3D_Tex* t,const void*){assert(t->live);++test_gpu_uploads;}
inline void C3D_TexFlush(C3D_Tex*){}
inline bool C2D_DrawImageAt(C2D_Image i,float,float,float,const void*,float,float){assert(i.tex->live);return true;}
