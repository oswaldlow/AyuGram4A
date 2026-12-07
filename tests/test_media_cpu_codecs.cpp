#include "tg3ds/ui/media_cpu.hpp"
#include "tg3ds/ui/avatar_pixels.hpp"
#include "tg3ds/ui/media_renderer.hpp"
#include <zlib.h>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>
using namespace tg3ds::ui;
std::size_t test_gpu_bytes=0,test_gpu_peak=0;
unsigned test_gpu_uploads=0,test_gpu_deletes=0;
bool test_gpu_fail=false;
MediaCpuResult await(std::uint64_t token){assert(token);auto end=std::chrono::steady_clock::now()+std::chrono::seconds(10);MediaCpuResult result;while(!take_media_cpu_result(token,result)){assert(std::chrono::steady_clock::now()<end);std::this_thread::yield();}return result;}
int main(){
// Exact real avatar decode bounds and worker-written raw cache.
for(const std::string name:{"160.jpg","32x32.png","256x256.png","257x257.png","31x31.png","160x80.png"}) {
 std::ifstream f("tests/fixtures/avatar-"+name,std::ios::binary);assert(f);
 std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(f),{}};
 const bool valid=name=="160.jpg"||name=="32x32.png"||name=="256x256.png";
 DecodedImage image;assert(decode_avatar_image(bytes,image)==valid);
 if(valid){assert(image.pixels.size()==1024);MediaCpuJob j;j.kind=MediaCpuKind::DecodeAvatarMemory;j.bytes=bytes;j.avatar_key={42,-3,77};j.path="/tmp/tg3ds-avatar-codec.bin";
 auto decoded=await(submit_media_cpu_job(j));assert(decoded.ok&&decoded.avatar_saved);
 j.kind=MediaCpuKind::DecodeAvatarFile;j.bytes.clear();auto disk=await(submit_media_cpu_job(j));assert(disk.ok&&disk.image.pixels==decoded.image.pixels);
 j.avatar_key.photo++;assert(!await(submit_media_cpu_job(j)).ok);std::remove(j.path.c_str());
 }
}
{DecodedImage image;assert(!decode_avatar_image({},image));assert(!decode_avatar_image({1,2,3},image));assert(!decode_avatar_image(std::vector<std::uint8_t>(128*1024+1),image));}

for(const std::string path:{"tests/fixtures/photo-zoom.png","vendor/libwebp/examples/test.webp"}){
 std::ifstream input(path,std::ios::binary);assert(input);std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(input),{}};
 for(int dim:{64,128,320}){MediaCpuJob file;file.kind=MediaCpuKind::DecodeFile;file.path=path;file.dimension=dim;auto f=await(submit_media_cpu_job(file));assert(f.ok&&std::max(f.image.width,f.image.height)<=dim);MediaCpuJob memory;memory.kind=MediaCpuKind::DecodeMemory;memory.bytes=bytes;memory.dimension=dim;auto m=await(submit_media_cpu_job(memory));assert(m.ok&&m.image.pixels==f.image.pixels);file.kind=MediaCpuKind::ValidateImageFile;auto v=await(submit_media_cpu_job(file));assert(v.ok&&v.image.width==f.image.width&&v.image.height==f.image.height&&v.image.pixels.empty());}
}
// Packed PNG subrange is read and decoded entirely by the worker.
const std::string pack_path="/tmp/tg3ds-media-cpu-range.pack";{std::ifstream png("tests/fixtures/photo-zoom.png",std::ios::binary);std::vector<char> bytes{std::istreambuf_iterator<char>(png),{}};std::ofstream pack(pack_path,std::ios::binary);pack<<"prefix";pack.write(bytes.data(),bytes.size());pack.close();MediaCpuJob range;range.kind=MediaCpuKind::DecodeImageFileRange;range.path=pack_path;range.offset=6;range.length=bytes.size();range.dimension=22;auto r=await(submit_media_cpu_job(range));assert(r.ok&&std::max(r.image.width,r.image.height)<=22);range.offset=7;assert(!await(submit_media_cpu_job(range)).ok);}std::remove(pack_path.c_str());
const std::string gif_path="/tmp/tg3ds-media-cpu-real.gif";const unsigned char gif_bytes[]={71,73,70,56,57,97,1,0,1,0,128,0,0,0,0,0,255,255,255,33,249,4,1,0,0,0,0,44,0,0,0,0,1,0,1,0,0,2,2,68,1,0,59};{std::ofstream file(gif_path,std::ios::binary);file.write(reinterpret_cast<const char*>(gif_bytes),sizeof(gif_bytes));}MediaCpuJob gif;gif.kind=MediaCpuKind::RenderGif;gif.path=gif_path;gif.gif_generation=1;auto gf=await(submit_media_cpu_job(gif));assert(gf.ok&&gf.image.width==1&&gf.frame_delay_ms>=67);auto loop=await(submit_media_cpu_job(gif));assert(loop.ok&&loop.image.pixels==gf.image.pixels);release_media_cpu_gif(1);gif.gif_generation=2;assert(await(submit_media_cpu_job(gif)).ok);release_media_cpu_gif(2);std::remove(gif_path.c_str());
MediaCpuJob photo;photo.kind=MediaCpuKind::DecodePhotoFile;photo.path="tests/fixtures/photo-zoom.png";auto p=await(submit_media_cpu_job(photo));assert(p.ok&&std::max(p.image.width,p.image.height)<=1024);
const std::string json=R"({"v":"5.5.2","fr":30,"ip":0,"op":30,"w":512,"h":512,"nm":"probe","ddd":0,"assets":[],"layers":[{"ddd":0,"ind":1,"ty":4,"nm":"box","sr":1,"ks":{"o":{"a":0,"k":100},"r":{"a":0,"k":0},"p":{"a":0,"k":[256,256,0]},"a":{"a":0,"k":[0,0,0]},"s":{"a":0,"k":[100,100,100]}},"ao":0,"shapes":[{"ty":"rc","d":1,"s":{"a":0,"k":[256,256]},"p":{"a":0,"k":[0,0]},"r":{"a":0,"k":0},"nm":"rectangle"},{"ty":"fl","c":{"a":0,"k":[1,0,0,1]},"o":{"a":0,"k":100},"r":1,"nm":"Fill"}],"ip":0,"op":30,"st":0,"bm":0}]})";
const std::string path="/tmp/tg3ds-media-cpu-real-codec.tgs";gzFile gzip=gzopen(path.c_str(),"wb");assert(gzip);assert(gzwrite(gzip,json.data(),json.size())==static_cast<int>(json.size()));assert(gzclose(gzip)==Z_OK);
// Production renderer + real worker/ThorVG, including loop-cache retirement.
tg3ds::Message sticker;sticker.id=99;sticker.media.kind=tg3ds::MediaKind::Sticker;sticker.media.mime_type="application/x-tgsticker";sticker.media.local_path=path;sticker.media.transfer_bytes=100;
for(unsigned frame=0;frame<240;++frame){set_media_animation_test_time(1000+frame*67);begin_media_frame();draw_media_thumbnail(sticker,0,0,128,128);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
auto stats=media_animation_stats(path,128);assert(stats.loads==1&&stats.cached_frames==15&&stats.renders==15&&!stats.scene_loaded);assert(test_gpu_bytes==128U*128U*4U);auto raster_count=stats.renders;
for(unsigned frame=240;frame<260;++frame){set_media_animation_test_time(1000+frame*67);begin_media_frame();assert(draw_media_thumbnail(sticker,0,0,128,128));}assert(media_animation_stats(path,128).renders==raster_count);shutdown_media_renderer();assert(test_gpu_bytes==0);
MediaCpuJob animation;animation.kind=MediaCpuKind::RenderTgs;animation.path=path;animation.dimension=128;animation.tgs_generation=100;MediaCpuJob validate;validate.kind=MediaCpuKind::ValidateTgs;validate.path=path;
auto a=submit_media_cpu_job(animation);auto v=submit_media_cpu_job(validate);auto first=await(a);assert(first.ok&&first.tgs_loaded&&first.metadata.total_frames==30&&first.metadata.duration_seconds==1);assert(std::any_of(first.image.pixels.begin(),first.image.pixels.end(),[](auto pixel){return pixel!=0;}));assert(await(v).ok);
animation.frame=15;auto later=await(submit_media_cpu_job(animation));assert(later.ok&&!later.tgs_loaded&&later.image.pixels==first.image.pixels);
release_media_cpu_tgs(0,100);shutdown_media_cpu();std::remove(path.c_str());
std::cout<<"media CPU real codecs: scaled PNG/WebP file-memory parity, validation dimensions, photo decode, serialized TGS validation/render ownership passed\n";
}
