#include "tg3ds/ui/media_renderer.hpp"
#include "tg3ds/ui/media_cpu.hpp"
#include <map>
#include "tg3ds/ui/animated_sticker.hpp"
#include "tg3ds/ui/gif_player.hpp"
#include "tg3ds/ui/media_format.hpp"
#include <iostream>
#include <cassert>
#include <array>
#include <algorithm>
#include <fstream>
#include <cstdio>
unsigned decodes=0;
std::size_t test_gpu_bytes=0,test_gpu_peak=0;
unsigned test_gpu_uploads=0,test_gpu_deletes=0;
bool test_gpu_fail=false;
std::array<unsigned,256> decoded_ids{};
int decoded_dimension=0;
namespace tg3ds::platform {std::uint64_t monotonic_time_microseconds(){return 100;}}
namespace tg3ds::ui {
bool decode_image_scaled(const std::vector<std::uint8_t>& bytes,int dimension,DecodedImage& out){++decodes;++decoded_ids[bytes[0]];decoded_dimension=dimension;if(bytes[0]==255)return false;int power=8;while(power<dimension)power*=2;out.width=out.height=dimension;out.texture_width=out.texture_height=power;out.pixels.resize(std::size_t(power)*power);return true;}
bool decode_image(const std::vector<std::uint8_t>& b,DecodedImage& out){return decode_image_scaled(b,320,out);}
bool decode_image_file_scaled(const std::string&,int d,DecodedImage& out){return decode_image_scaled({200},d,out);}
bool decode_image_file(const std::string& s,DecodedImage& out){return decode_image_file_scaled(s,320,out);}
bool decode_photo_file(const std::string& s,DecodedImage& out){return decode_image_file(s,out);}
bool is_tgs_mime_type(const std::string& s){return s=="application/x-tgsticker";}
TgsPlayer::TgsPlayer()=default;TgsPlayer::~TgsPlayer()=default;
bool TgsPlayer::load_file(const std::string&,int,std::string&){return false;}
bool TgsPlayer::render_frame(float,DecodedImage&,std::string&){return false;}
float TgsPlayer::frame_at(std::uint64_t)const{return 0;}
const TgsMetadata& TgsPlayer::metadata()const{static TgsMetadata m;return m;}
GifPlayer::GifPlayer()=default;GifPlayer::~GifPlayer()=default;
bool GifPlayer::load_file(const std::string&,std::string&){return false;}
bool GifPlayer::next_frame(DecodedImage&,std::string&){return false;}
bool GifPlayer::restart(){return false;}int GifPlayer::delay_ms()const{return 67;}
MediaFileInfo inspect_media_file(const std::string&){return {};}
bool media_format_is_image(MediaFormat){return false;}
}

namespace tg3ds::ui {
std::map<std::uint64_t,MediaCpuJob> test_jobs;std::uint64_t test_token=0;
bool test_hold_jobs=false;
std::uint64_t submit_media_cpu_job(MediaCpuJob job){if(test_jobs.size()>=3)return 0;auto token=++test_token;test_jobs.emplace(token,std::move(job));return token;}
bool take_media_cpu_result(std::uint64_t token,MediaCpuResult& result){auto it=test_jobs.find(token);if(it==test_jobs.end()||test_hold_jobs)return false;auto job=std::move(it->second);test_jobs.erase(it);result={};if(job.kind==MediaCpuKind::DecodeMemory)result.ok=decode_image_scaled(job.bytes,job.dimension,result.image);else if(job.kind==MediaCpuKind::DecodeFile||job.kind==MediaCpuKind::DecodePhotoFile)result.ok=decode_image_file_scaled(job.path,job.dimension,result.image);return true;}
void cancel_media_cpu_job(std::uint64_t token){test_jobs.erase(token);}
void release_media_cpu_tgs(std::size_t,std::uint64_t){}
void release_media_cpu_gif(std::uint64_t){}
void shutdown_media_cpu(){test_jobs.clear();test_hold_jobs=false;}
}

using namespace tg3ds;
using namespace tg3ds::ui;
std::vector<Message> page(unsigned count,unsigned start=1){std::vector<Message> m(count);for(unsigned i=0;i<count;++i){m[i].id=start+i;m[i].media.kind=MediaKind::Sticker;m[i].media.mime_type="image/webp";m[i].media.thumbnail={std::uint8_t(start+i)};}return m;}
unsigned frame(const std::vector<Message>& items,float size=14,bool preview=false){begin_media_frame();auto before=decodes;unsigned drawn=0;if(preview&&!items.empty())drawn+=draw_media_thumbnail(items.front(),0,0,196,142);for(auto& m:items)drawn+=draw_media_thumbnail(m,0,0,size,size);assert(decodes-before<=1);return drawn;}
void reset(){shutdown_media_renderer();assert(test_gpu_bytes==0);decodes=0;decoded_ids.fill(0);test_gpu_peak=0;test_gpu_fail=false;}
int main(){
// Hidden incoming media cannot submit decode work or reuse a revealed texture.
reset();auto hidden=page(1);hidden[0].media.spoiler=true;
for(int i=0;i<5;++i)assert(frame(hidden)==0);
assert(decodes==0&&test_jobs.empty()&&test_gpu_bytes==0);
hidden[0].media.spoiler=false;frame(hidden);assert(frame(hidden)==1);
hidden[0].media.spoiler=true;assert(frame(hidden)==0);assert(decodes==1);
// Self-destructing media is unsupported on this client, even after a file was
// downloaded earlier or when callers go straight to a full/file preview.
hidden[0].media.ttl_seconds=3;
assert(!draw_media_full(hidden[0],0,0,300,200));
assert(!draw_media_document_preview(hidden[0],0,0,300,200));
assert(frame(hidden)==0);
// A viewer closed by expiry cancels pending full-photo decode immediately and
// releases an already uploaded frame; no stale slot survives reconciliation.
reset();Message full;full.id=42;full.media.kind=MediaKind::Photo;full.media.local_path="expired-photo.jpg";
test_hold_jobs=true;begin_media_frame();assert(!draw_media_full(full,0,0,300,200));
assert(test_jobs.size()==1&&media_full_loading());close_media_full();
assert(test_jobs.empty()&&!media_full_loading()&&test_gpu_bytes==0);
test_hold_jobs=false;begin_media_frame();assert(!draw_media_full(full,0,0,300,200));
begin_media_frame();assert(draw_media_full(full,0,0,300,200));assert(test_gpu_bytes>0);
close_media_full();assert(test_gpu_bytes==0&&!media_full_loading());
// Sponsored videos reuse the bounded poster path, without decoding a movie.
reset();auto video=page(1);video[0].media.kind=MediaKind::Video;
frame(video);assert(frame(video)==1&&decodes==1);video[0].media.spoiler=true;assert(frame(video)==0);
for(unsigned count:{6U,7U,12U,64U}){reset();auto p=page(count);unsigned drawn=0;for(unsigned i=0;i<count*3+2;++i)drawn=frame(p);assert(drawn==count);assert(decodes==count);for(int i=0;i<20;++i)assert(frame(p)==count);assert(decodes==count);assert(test_gpu_peak<=4U*1024U*1024U);}
reset();auto grid=page(12);for(int i=0;i<40;++i)frame(grid,58,true);assert(decodes==13);for(int i=0;i<20;++i)assert(frame(grid,58,true)==13);assert(decodes==13);assert(test_gpu_bytes==1024U*1024U+12U*128U*128U*4U);
// Oversubscribed stable working set does not constantly evict or decode.
reset();auto overflow=page(80);for(int i=0;i<150;++i)frame(overflow);assert(decodes==64);for(int i=0;i<10;++i)frame(overflow);assert(decodes==64);
// A new page replaces old non-visible slots after their last GPU frame.
auto next=page(12,100);for(int i=0;i<40;++i)frame(next);for(auto& m:next)assert(decoded_ids[std::size_t(m.media.thumbnail[0])]==1);assert(frame(next)==12);
// Content and target size are independent cache identity components.
reset();auto changed=page(1);frame(changed);assert(frame(changed)==1);assert(decoded_dimension==64);frame(changed,58);assert(frame(changed,58)==1);assert(decoded_dimension==128);changed[0].media.thumbnail={3};frame(changed);assert(frame(changed)==1);assert(decodes==3);assert(frame(changed)==1);assert(decodes==3);
// Negative cache is sticky, including GPU allocation failure.
reset();auto broken=page(1,255);for(int i=0;i<15;++i)assert(frame(broken)==0);assert(decodes==1);reset();test_gpu_fail=true;auto good=page(1);for(int i=0;i<15;++i)assert(frame(good)==0);assert(decodes==1);assert(test_gpu_bytes==0);
// Byte pressure must not churn the same visible set indefinitely.
reset();auto large=page(8);for(int i=0;i<20;++i)frame(large,200);assert(test_gpu_peak<=4U*1024U*1024U);auto count=decodes;for(int i=0;i<20;++i)frame(large,200);assert(decodes==count);assert(count==8);
// File-backed identity includes completed transfer bytes.
reset();const std::string path="/tmp/tg3ds-renderer-cache-test.bin";{std::ofstream out(path);out<<"test";}auto file=page(1);file[0].media.thumbnail.clear();file[0].media.local_path=path;file[0].media.transfer_bytes=4;frame(file);assert(frame(file)==1);assert(frame(file)==1);assert(decodes==1);file[0].media.transfer_bytes=5;frame(file);assert(frame(file)==1);assert(decodes==2);std::remove(path.c_str());
// A page change must cancel hidden jobs, otherwise unread worker results fill
// the bounded queue and starve the new page forever.
reset();test_hold_jobs=true;auto old=page(12);for(int i=0;i<5;++i)frame(old);assert(test_jobs.size()==3);auto fresh=page(12,100);frame(fresh);frame(fresh);test_hold_jobs=false;for(int i=0;i<40;++i)frame(fresh);assert(frame(fresh)==12);for(unsigned i=1;i<=12;++i)assert(decoded_ids[i]==0);
reset();std::cout<<"media renderer: bounded cold work, 12-card warm cache, size variants, visible pinning, byte budget, content invalidation, negative cache, GPU ownership passed\n";
}
