#include "tg3ds/ui/media_cpu.hpp"
#include "tg3ds/ui/gif_player.hpp"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <fstream>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>
using namespace tg3ds::ui;
namespace {
const auto main_thread=std::this_thread::get_id();
std::mutex gate_mutex;
std::condition_variable gate_cv;
bool block_worker=false,worker_entered=false;
std::vector<int> work_order;
std::atomic<unsigned> creates{0},deletes{0},loads{0},renders{0};
void work(int id){assert(std::this_thread::get_id()!=main_thread);std::unique_lock<std::mutex> lock(gate_mutex);work_order.push_back(id);worker_entered=true;gate_cv.notify_all();gate_cv.wait(lock,[]{return !block_worker;});}
void block(){std::lock_guard<std::mutex> lock(gate_mutex);worker_entered=false;block_worker=true;}
void await_entry(){std::unique_lock<std::mutex> lock(gate_mutex);assert(gate_cv.wait_for(lock,std::chrono::seconds(3),[]{return worker_entered;}));}
void unblock(){std::lock_guard<std::mutex> lock(gate_mutex);block_worker=false;gate_cv.notify_all();}
MediaCpuResult await(std::uint64_t token){assert(token);auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);MediaCpuResult result;while(!take_media_cpu_result(token,result)){assert(std::chrono::steady_clock::now()<end);std::this_thread::yield();}return result;}
MediaCpuJob image(unsigned id=1){MediaCpuJob job;job.bytes={std::uint8_t(id)};job.dimension=64;return job;}
MediaCpuJob animation(unsigned generation=1){MediaCpuJob job;job.kind=MediaCpuKind::RenderTgs;job.dimension=32;job.tgs_slot=0;job.tgs_generation=generation;job.path="fake.tgs";return job;}
}
namespace tg3ds::ui {
GifPlayer::GifPlayer(){assert(std::this_thread::get_id()!=main_thread);}
GifPlayer::~GifPlayer(){assert(std::this_thread::get_id()!=main_thread);}
bool GifPlayer::load_file(const std::string&,std::string&){work(200);return true;}
bool GifPlayer::next_frame(DecodedImage& image,std::string&){work(201);image.width=image.height=image.texture_width=image.texture_height=8;image.pixels.resize(64);return true;}
bool GifPlayer::restart(){assert(std::this_thread::get_id()!=main_thread);return true;}
int GifPlayer::delay_ms()const{return 80;}
struct TgsPlayer::Impl {};
TgsPlayer::TgsPlayer(){assert(std::this_thread::get_id()!=main_thread);++creates;}
TgsPlayer::~TgsPlayer(){assert(std::this_thread::get_id()!=main_thread);++deletes;}
bool TgsPlayer::load_file(const std::string&,int,std::string&){work(100);++loads;return true;}
bool TgsPlayer::render_frame(float,DecodedImage& result,std::string&){work(101);++renders;result.width=result.height=result.texture_width=result.texture_height=32;result.pixels.resize(1024);return true;}
const TgsMetadata& TgsPlayer::metadata()const{static TgsMetadata result{512,512,60,1,1000};return result;}
bool validate_tgs_file(const std::string& path,std::string& error){TgsPlayer p;return p.load_file(path,32,error);}
bool decode_avatar_image(const std::vector<std::uint8_t>& bytes,DecodedImage& out) {
 if(bytes.empty())return false;work(bytes[0]);out.width=out.height=out.texture_width=out.texture_height=32;out.pixels.resize(1024);return bytes[0]!=255;
}
bool decode_image_scaled(const std::vector<std::uint8_t>& bytes,int dimension,DecodedImage& out){work(bytes[0]);out.width=out.height=out.texture_width=out.texture_height=dimension;out.pixels.resize(std::size_t(dimension)*dimension);return bytes[0]!=255;}
bool decode_image_file_scaled(const std::string&,int dimension,DecodedImage& out){return decode_image_scaled({3},dimension,out);}
bool decode_photo_file(const std::string&,DecodedImage& out){return decode_image_scaled({4},1024,out);}
}
int main(){
// CPU work remains blocked while the caller keeps submitting/cancelling.
block();auto a=submit_media_cpu_job(image(1));await_entry();auto b=submit_media_cpu_job(image(2));auto c=submit_media_cpu_job(image(3));assert(a&&b&&c);assert(!submit_media_cpu_job(image(4)));cancel_media_cpu_job(b);auto d=submit_media_cpu_job(image(4));assert(d);cancel_media_cpu_job(a);unblock();assert(await(c).ok);assert(await(d).ok);MediaCpuResult ignored;assert(!take_media_cpu_result(a,ignored));assert(!take_media_cpu_result(b,ignored));
// Unread completed results count toward backpressure, not an unbounded queue.
a=submit_media_cpu_job(image(5));b=submit_media_cpu_job(image(6));c=submit_media_cpu_job(image(7));assert(a&&b&&c);assert(!submit_media_cpu_job(image(8)));assert(await(a).ok);assert(await(b).ok);assert(await(c).ok);
// Presentation cannot starve promotion: three retained image jobs leave one
// slot for validation, which runs ahead of queued presentations. Busy retries
// retain exactly the original byte allocation until accepted.
{std::lock_guard<std::mutex> lock(gate_mutex);work_order.clear();}
block();a=submit_media_cpu_job(image(30));await_entry();b=submit_media_cpu_job(image(31));c=submit_media_cpu_job(image(32));
auto reserved=image(33);reserved.kind=MediaCpuKind::ValidateImageMemory;d=try_submit_media_cpu_job(reserved);assert(d&&reserved.bytes.empty());
auto retry=image(34);retry.kind=MediaCpuKind::ValidateImageMemory;retry.bytes.resize(1024*1024,34);const auto* allocation=retry.bytes.data();assert(!try_submit_media_cpu_job(retry)&&retry.bytes.data()==allocation&&retry.bytes.size()==1024*1024);
unblock();assert(await(d).ok);{std::lock_guard<std::mutex> lock(gate_mutex);assert(work_order.size()>=2&&work_order[0]==30&&work_order[1]==33);}
// Even while all three presentation results remain unread, repeated promotion
// jobs make progress in the reservation.
for(int i=0;i<4;++i){auto promotion=image(35);promotion.kind=MediaCpuKind::ValidateImageMemory;assert(await(try_submit_media_cpu_job(promotion)).ok);}
assert(!submit_media_cpu_job(image(36)));assert(await(a).ok&&await(b).ok&&await(c).ok);
d=try_submit_media_cpu_job(retry);assert(d&&retry.bytes.empty());assert(await(d).ok);
// A per-token cancellation barrier leaves unrelated queued work/results intact.
block();a=submit_media_cpu_job(image(20));await_entry();b=submit_media_cpu_job(image(21));std::atomic<bool> cancelled{false};std::thread barrier([&]{cancel_media_cpu_job_and_wait(a);cancelled=true;});std::this_thread::sleep_for(std::chrono::milliseconds(10));assert(!cancelled);unblock();barrier.join();assert(cancelled);assert(await(b).ok);assert(!take_media_cpu_result(a,ignored));
// A validation result preserves dimensions without retaining decoded pixels.
auto validation=image(8);validation.kind=MediaCpuKind::ValidateImageMemory;auto vr=await(submit_media_cpu_job(std::move(validation)));assert(vr.ok&&vr.image.width==64&&vr.image.pixels.empty());auto failure=await(submit_media_cpu_job(image(255)));assert(!failure.ok&&!failure.error.empty());
// Validation gets priority over an already queued presentation frame.
{std::lock_guard<std::mutex> lock(gate_mutex);work_order.clear();}block();a=submit_media_cpu_job(image(10));await_entry();b=submit_media_cpu_job(animation());validation=image(11);validation.kind=MediaCpuKind::ValidateImageMemory;c=submit_media_cpu_job(std::move(validation));unblock();assert(await(a).ok);assert(await(c).ok);auto first=await(b);assert(first.ok&&first.tgs_loaded&&first.metadata.total_frames==60);{std::lock_guard<std::mutex> lock(gate_mutex);assert(work_order.size()>=4&&work_order[0]==10&&work_order[1]==11&&work_order[2]==100);}
// A worker-owned scene survives frames, and retired generations cannot revive.
auto next=animation();next.frame=3;auto same=await(submit_media_cpu_job(next));assert(same.ok&&!same.tgs_loaded);release_media_cpu_tgs(0,1);auto retired=await(submit_media_cpu_job(animation()));assert(!retired.ok);auto fresh=await(submit_media_cpu_job(animation(2)));assert(fresh.ok&&fresh.tgs_loaded);assert(creates==2&&loads==2);
// Cancelled running load and replacement generation do not cross ownership.
block();auto third=animation(3);a=submit_media_cpu_job(third);await_entry();cancel_media_cpu_job(a);release_media_cpu_tgs(0,3);b=submit_media_cpu_job(animation(4));unblock();assert(await(b).ok);assert(!take_media_cpu_result(a,ignored));
// Shutdown joins the operation before destroying its scenes/services.
block();a=submit_media_cpu_job(image(12));await_entry();std::atomic<bool> joined{false};std::thread closing([&]{shutdown_media_cpu();joined=true;});std::this_thread::sleep_for(std::chrono::milliseconds(10));assert(!joined);unblock();closing.join();assert(joined);assert(creates==deletes);assert(!take_media_cpu_result(a,ignored));
MediaCpuJob gif;gif.kind=MediaCpuKind::RenderGif;gif.gif_generation=1;gif.path="test.gif";auto g=await(submit_media_cpu_job(gif));assert(g.ok&&g.frame_delay_ms==80);release_media_cpu_gif(1);assert(!await(submit_media_cpu_job(gif)).ok);gif.gif_generation=2;assert(await(submit_media_cpu_job(gif)).ok);
// Real bounded append validates the exact file offset and never overwrites
// a nonempty generation at offset zero; duplicate tails are rejected.
const std::string path="/tmp/tg3ds-media-cpu-append-test.bin";std::remove(path.c_str());
MediaCpuJob append;append.kind=MediaCpuKind::AppendFile;append.path=path;append.bytes={'O','g','g','S'};assert(await(submit_media_cpu_job(append)).ok);assert(!await(submit_media_cpu_job(append)).ok);append.offset=3;assert(!await(submit_media_cpu_job(append)).ok);append.offset=4;append.bytes={'O','p','u','s','H','e','a','d'};assert(await(submit_media_cpu_job(append)).ok);assert(!await(submit_media_cpu_job(append)).ok);
MediaCpuJob audio;audio.kind=MediaCpuKind::ValidateAudioFile;audio.path=path;assert(await(submit_media_cpu_job(audio)).ok);{std::ifstream file(path,std::ios::binary|std::ios::ate);assert(file.tellg()==12);}std::remove(path.c_str());assert(!await(submit_media_cpu_job(audio)).ok);
append.offset=-1;assert(!submit_media_cpu_job(append));append.offset=0;append.bytes.resize(1024U*1024U+1);assert(!submit_media_cpu_job(append));
// Restart preserves non-reusable token/generation identities.
auto restarted=await(submit_media_cpu_job(animation(5)));assert(restarted.ok&&restarted.tgs_loaded);shutdown_media_cpu();assert(creates==deletes);
std::cout<<"media CPU worker: off-thread ownership, bounded backpressure, validation priority/dimensions, cancellation, TGS generation isolation, join and restart passed\n";
}
