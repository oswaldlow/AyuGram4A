#pragma once
#include "citro2d.h"
namespace Gui {
int loadFont(C2D_Font& font,const char* path);
int unloadFont(C2D_Font font);
void DrawString(float,float,float,u32,const std::string&,int,int,C2D_Font,int);
}
