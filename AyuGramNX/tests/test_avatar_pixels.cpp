#include "tg3ds/ui/avatar_pixels.hpp"
#include <cassert>
#include <fstream>
#include <unistd.h>
using namespace tg3ds;
using namespace tg3ds::ui;
int main() {
 char dir[]="/tmp/tg3ds-avatar.XXXXXX";assert(mkdtemp(dir));
 const std::string prefix=std::string(dir)+"/avatar";
 AvatarKey key{1,-11,991};const auto path=avatar_disk_path(prefix,key);
 DecodedImage input;input.width=input.height=input.texture_width=input.texture_height=32;
 input.pixels.assign(1024,0xff8000ffU);mask_avatar_pixels(input);
 assert((input.pixels[0]&0xff)==0);
 const auto center=((16/8)*4+16/8)*64;assert(input.pixels[center]==0xff8000ffU);
 assert(save_avatar_pixels(path,key,input));DecodedImage output;
 assert(load_avatar_pixels(path,key,output)&&input.pixels==output.pixels);
 assert(!load_avatar_pixels(path,{2,-11,991},output));
 assert(!load_avatar_pixels(path,{1,-10,991},output));
 assert(!load_avatar_pixels(path,{1,-11,992},output));
 {std::fstream file(path,std::ios::binary|std::ios::in|std::ios::out);file.seekp(100);file.put(42);}
 assert(!load_avatar_pixels(path,key,output));
 assert(save_avatar_pixels(path,key,input));
 {std::ofstream file(path,std::ios::binary|std::ios::app);file.put(1);}
 assert(!load_avatar_pixels(path,key,output));
 {std::ofstream file(path,std::ios::binary|std::ios::trunc);file<<"TG3AVA1";}
 assert(!load_avatar_pixels(path,key,output));
 assert(!save_avatar_pixels("",key,input));
 assert(!save_avatar_pixels(path,{0,1,2},input));
 input.pixels.resize(1);mask_avatar_pixels(input);assert(!save_avatar_pixels(path,key,input));
 std::remove(path.c_str());rmdir(dir);
 std::puts("avatar pixels: fixed footprint, circular mask, key/account separation, CRC, truncation/extra bytes and safe replacement PASS");
}
