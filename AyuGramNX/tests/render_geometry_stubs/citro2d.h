#pragma once
#include "3ds.h"
struct C3D_Tex{};
// fonts.hpp exposes font handles for the metrics diagnostics; this stub
// only needs the type to exist, never to be dereferenced.
struct C2D_Font_s;
using C2D_Font = C2D_Font_s*;
struct Tex3DS_SubTexture {u16 width,height;float left,top,right,bottom;};
struct C2D_Image {C3D_Tex* tex;const Tex3DS_SubTexture* sub;};
constexpr int GPU_RGBA8=0,GPU_LINEAR=0,GPU_CLAMP_TO_EDGE=0;
inline bool C3D_TexInit(C3D_Tex*,u16,u16,int){return true;}
inline void C3D_TexDelete(C3D_Tex*){}
inline void C3D_TexSetFilter(C3D_Tex*,int,int){}
inline void C3D_TexSetWrap(C3D_Tex*,int,int){}
inline void C3D_TexUpload(C3D_Tex*,const void*){}
inline void C3D_TexFlush(C3D_Tex*){}
inline bool C2D_DrawImageAt(C2D_Image,float,float,float,const void*,float,float){return true;}
constexpr int C2D_AlignRight=1,GPU_ALWAYS=0,GPU_SCISSOR_DISABLE=0,GPU_SCISSOR_NORMAL=1,GPU_WRITE_COLOR=0;
constexpr u32 C2D_Color32(int,int,int,int){return 0;}
inline void C2D_Flush(){}
inline void C2D_Prepare(){}
inline void C3D_DepthTest(bool,int,int){}
inline void C3D_SetScissor(int,u32,u32,u32,u32){}
constexpr int C2D_AlignCenter=2;
#include <array>
#include <vector>
extern std::vector<std::array<float,7>> test_triangles;
extern unsigned audit_triangles,audit_rects;
inline void C2D_DrawTriangle(float x,float y,u32,float a,float b,u32,float c,float d,u32,float z){++audit_triangles;test_triangles.push_back({x,y,a,b,c,d,z});}
inline void C2D_DrawRectSolid(float,float,float,float,float,u32){++audit_rects;}
inline void C2D_TargetClear(int,u32){}
