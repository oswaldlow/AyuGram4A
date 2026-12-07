#include "tg3ds/platform/slow_trace.hpp"
#include <cassert>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <unistd.h>
using namespace tg3ds::platform;
namespace detail=tg3ds::platform::performance_detail;
namespace tg3ds::platform {std::int64_t monotonic_time_microseconds(){static std::atomic<std::int64_t> clock{1};return clock.fetch_add(10);}}
namespace {
std::string path,temp,previous;
unsigned rename_step=0;
bool reject_promote=false;
std::mutex writer_mutex;std::condition_variable writer_cv;bool block_writer=false,writer_entered=false;
int fat_rename(const char* from,const char* to){++rename_step;if(rename_step==1 || (reject_promote&&rename_step==3)){errno=EEXIST;return -1;}return std::rename(from,to);}
int held_rename(const char* from,const char* to){{std::unique_lock<std::mutex> lock(writer_mutex);writer_entered=true;writer_cv.notify_all();writer_cv.wait(lock,[]{return !block_writer;});}return std::rename(from,to);}
std::string read(const std::string& file){std::ifstream input(file);return {std::istreambuf_iterator<char>(input),{}};}
void old_file(){std::ofstream out(path);out<<"previous-complete-snapshot";}
}
int main(){
 // Reservation is not usage. A nearly fully committed 124MiB process can
 // still have 92MiB available inside its preallocated pools.
 constexpr std::uint64_t mib=1024*1024;
 const auto memory=account_memory(124*mib,124*mib,88*mib,20*mib,32*mib,24*mib);
 assert(memory.valid && memory.other_committed==4*mib && memory.linear_live==8*mib);
 assert(memory.live_estimate==32*mib && memory.free_estimate==92*mib);
 assert(!account_memory(124,125,80,10,32,20).valid);
 assert(!account_memory(124,124,88,89,32,20).valid);
 assert(!account_memory(124,124,88,10,32,33).valid);

 {ScopedSlowTrace disabled("disabled",nullptr,false);}auto& initial=detail::state();assert(initial.data.stages[0].name[0]==0);
 std::int64_t accumulated=10;{ScopedSlowTrace scoped("accumulated",&accumulated);accumulated=37;}assert(initial.data.stages[0].total==27);
 record_performance_sample("direct",123);assert(initial.data.stages[1].total==123);initial.data={};
 char dir[]="/tmp/tg3ds-slow-trace.XXXXXX";assert(mkdtemp(dir));path=std::string(dir)+"/trace.log";temp=path+".tmp";previous=path+".prev";detail::test_path=path.c_str();detail::test_temporary=temp.c_str();detail::test_previous=previous.c_str();
 auto& s=detail::state();char transient[]="dynamic";detail::record(transient,1000);transient[0]='X';detail::record("dynamic",1001);detail::record("dynamic",1000001);assert(std::string(s.data.stages[0].name.data())=="dynamic");assert(s.data.stages[0].count==3&&s.data.stages[0].maximum==1000001);assert(s.data.stages[0].buckets[0]==1&&s.data.stages[0].buckets[1]==1&&s.data.stages[0].buckets[11]==1);
 detail::record(nullptr,1);detail::record("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",1);for(unsigned i=0;i+1<s.data.stages.size();++i){auto name="stage"+std::to_string(i);detail::record(name.c_str(),10);}detail::record("overflow",1);assert(s.data.dropped==3);
 std::unique_lock<std::mutex> held(s.mutex);std::atomic<bool> recorded{false};std::thread producer([&]{detail::record("dynamic",3);recorded=true;});auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(1);while(!recorded&&std::chrono::steady_clock::now()<deadline)std::this_thread::yield();const bool did_not_block=recorded.load();held.unlock();producer.join();assert(did_not_block&&s.contended==1);
 // Recent diagnostic labels are owned, bounded, chronological and sanitized.
 for(unsigned i=0;i<140;++i)record_diagnostic_event(("call/step "+std::to_string(i)).c_str(),i);
 record_diagnostic_event("call/error\ninvalid",-7);
 assert(s.data.diagnostic_count==141);
 // Promotion on FAT preserves a full old generation; failed promotion rolls back.
 old_file();detail::test_rename=fat_rename;rename_step=0;assert(detail::write(s.data));assert(rename_step==3&&read(previous)=="previous-complete-snapshot");assert(read(path).find("dynamic 3 ")!=std::string::npos);
 const auto diag=read(path);assert(diag.find("call/step 0 value=")==std::string::npos);
 assert(diag.find("call/step 13 value=13")!=std::string::npos);
 assert(diag.find("call/step 139 value=139")<diag.find("call/error?invalid value=-7"));
 old_file();rename_step=0;reject_promote=true;assert(!detail::write(s.data));assert(rename_step==4&&read(path)=="previous-complete-snapshot");detail::test_rename=nullptr;
 // Thread setup failures retain previous output and can be retried, no new().
 detail::test_attr_init_error=EINVAL;s.next_export=0;pump_performance_trace();assert(!s.started&&s.done);detail::test_attr_init_error=0;
 detail::test_attr_stack_error=EINVAL;s.next_export=0;pump_performance_trace();assert(!s.started&&s.done);detail::test_attr_stack_error=0;
 detail::test_create_error=EAGAIN;s.next_export=0;pump_performance_trace();assert(!s.started&&s.done);detail::test_create_error=0;assert(read(path)=="previous-complete-snapshot");
 // Background export owns a fixed snapshot. Final joins it, then exports final totals.
 {std::lock_guard<std::mutex> lock(s.mutex);s.data={};}detail::record("first",12);{std::lock_guard<std::mutex> lock(writer_mutex);block_writer=true;writer_entered=false;}detail::test_rename=held_rename;s.next_export=0;pump_performance_trace();assert(s.started);{std::unique_lock<std::mutex> lock(writer_mutex);assert(writer_cv.wait_for(lock,std::chrono::seconds(2),[]{return writer_entered;}));}
 s.next_export=0;pump_performance_trace();detail::record("final",99);std::atomic<bool> final_done{false};std::thread ending([&]{pump_performance_trace(true);final_done=true;});std::this_thread::sleep_for(std::chrono::milliseconds(10));assert(!final_done);{std::lock_guard<std::mutex> lock(writer_mutex);block_writer=false;writer_cv.notify_all();}ending.join();assert(final_done&&!s.started);const auto text=read(path);assert(text.find("first 1 12 12")!=std::string::npos&&text.find("final 1 99 99")!=std::string::npos&&text.find("dropped=1")!=std::string::npos);detail::test_rename=nullptr;
 std::remove(path.c_str());std::remove(temp.c_str());std::remove(previous.c_str());rmdir(dir);
 std::puts("slow trace: bounded owned names/histograms, nonblocking contention, FAT fallback/rollback, pthread setup failures, background snapshot and final join passed");
}
