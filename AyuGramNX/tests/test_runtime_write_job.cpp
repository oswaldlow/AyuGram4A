#include "tg3ds/app/runtime_write_job.hpp"
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace app=tg3ds::app;
namespace mt=tg3ds::mtproto;
namespace fs=std::filesystem;
namespace {
std::mutex mutex;std::condition_variable changed;
bool block=false,entered=false,released=false,fail_start=false,fail_write=false;
pthread_t writer{};
bool hook(const char* operation,const char*) {
 if(!std::strcmp(operation,"start"))return !fail_start;
 assert(!std::strcmp(operation,"write"));
 std::unique_lock<std::mutex> lock(mutex);writer=pthread_self();entered=true;changed.notify_all();
 if(block)assert(changed.wait_for(lock,std::chrono::seconds(5),[]{return released;}));
 return !fail_write;
}
void wait_entered() {
 std::unique_lock<std::mutex> lock(mutex);
 assert(changed.wait_for(lock,std::chrono::seconds(5),[]{return entered;}));
 assert(!pthread_equal(writer,pthread_self()));
}
void release() {std::lock_guard<std::mutex> lock(mutex);released=true;changed.notify_all();}
mt::SessionState state(int generation) {
 mt::SessionState s;s.reset(100+generation);s.server_salt=200+generation;
 s.time_offset_seconds=3+generation;s.last_outgoing_message_id=400+generation*4;
 s.content_sequence=50+generation;s.accept_incoming_message_id(601+generation*4);
 return s;
}
mt::SessionState load(const std::string& path,const mt::AuthKeyId& key) {
 mt::SessionState s;std::string error;
 assert(mt::load_session_state(path,key,s,error)==mt::SessionStateLoadStatus::Loaded);return s;
}
void check(const mt::SessionState& s,int generation) {
 const auto expected=state(generation);
 assert(s.session_id==expected.session_id&&s.server_salt==expected.server_salt);
 assert(s.time_offset_seconds==expected.time_offset_seconds&&s.last_outgoing_message_id==expected.last_outgoing_message_id);
 assert(s.content_sequence==expected.content_sequence&&s.incoming_message_id_count==expected.incoming_message_id_count);
 assert(s.incoming_message_ids==expected.incoming_message_ids);
}
void save(const std::string& path,const mt::AuthKeyId& key,int generation) {
 app::RuntimeWriteJob job(path,key,state(generation));job.wait();
 assert(job.result()&&job.result()->saved&&job.result()->error.empty());
}
}
int main() {
 char directory[]="/tmp/tg3ds-runtime-job.XXXXXX";assert(mkdtemp(directory));const std::string root=directory;
 mt::AuthKeyId key{};key[0]=7;const auto expected_key=key;
 const std::string path=root+"/state";save(path,key,1);
 assert(fs::file_size(path)==352);check(load(path,key),1);
 app::set_runtime_write_job_hook(hook);block=true;entered=false;released=false;
 auto snapshot=state(2);std::string mutable_path=path;
 {
  app::RuntimeWriteJob job(mutable_path,key,snapshot);wait_entered();
  mutable_path=root+"/wrong";key.fill(9);snapshot=state(99);
  assert(!job.done()&&job.result()==nullptr);
  for(int i=0;i<10000;++i)assert(job.result()==nullptr);
  check(load(path,expected_key),1);release();job.wait();job.wait();
  assert(job.done()&&job.result()->saved&&job.result()->error.empty());
 }
 key=expected_key;block=false;check(load(path,key),2);assert(!fs::exists(mutable_path));
 // The destructor must not return while the writer still owns the path.
 entered=false;released=false;block=true;
 {
  auto job=std::make_unique<app::RuntimeWriteJob>(path,key,state(3));wait_entered();
  std::thread unblock([]{std::this_thread::sleep_for(std::chrono::milliseconds(25));release();});
  job.reset();{std::lock_guard<std::mutex> lock(mutex);assert(released);}unblock.join();
 }
 block=false;check(load(path,key),3);
 fail_start=true;
 {app::RuntimeWriteJob job(path,key,state(4));assert(job.done()&&!job.result()->saved&&!job.result()->error.empty());job.wait();}
 fail_start=false;check(load(path,key),3);
 fail_write=true;
 {app::RuntimeWriteJob job(path,key,state(4));job.wait();assert(!job.result()->saved&&!job.result()->error.empty());}
 fail_write=false;app::set_runtime_write_job_hook(nullptr);check(load(path,key),3);
 {app::RuntimeWriteJob job("",key,state(4));assert(job.done()&&!job.result()->saved);}
 {app::RuntimeWriteJob job(path,key,{});assert(job.done()&&!job.result()->saved);}
 {auto invalid=state(4);invalid.incoming_message_id_count=33;app::RuntimeWriteJob job(path,key,invalid);job.wait();assert(!job.result()->saved);}
 check(load(path,key),3);
 {app::RuntimeWriteJob job(root+"/missing/state",key,state(4));job.wait();assert(!job.result()->saved&&!job.result()->error.empty());}
 const auto occupied=root+"/occupied";fs::create_directory(occupied);std::ofstream(occupied+"/marker")<<"keep";
 {app::RuntimeWriteJob job(occupied,key,state(4));job.wait();assert(!job.result()->saved&&!job.result()->error.empty());}
 assert(fs::exists(occupied+"/marker")&&!fs::exists(occupied+".tmp"));
 mt::SessionState wrong;std::string error;auto foreign=key;foreign[0]++;
 assert(mt::load_session_state(path,foreign,wrong,error)==mt::SessionStateLoadStatus::Invalid);
 // A crash can leave an older checkpoint than packets already sent. A new
 // process session preserves only salt/clock and starts fresh sequence/replay
 // state; it never resumes a stale transport sequence under the same session.
 auto restarted=load(path,key);restarted.restart_preserving_transport_state(123456);
 assert(restarted.session_id==123456&&restarted.server_salt==state(3).server_salt);
 assert(restarted.time_offset_seconds==state(3).time_offset_seconds);
 assert(restarted.content_sequence==0&&restarted.last_outgoing_message_id==0&&restarted.incoming_message_id_count==0);
 for(auto id:restarted.incoming_message_ids)assert(id==0);
 assert(restarted.next_sequence_number(true)==1);
 fs::remove_all(root);
 std::cout<<"Runtime write job PASS: owned path/key/state, background thread, nonblocking publication, wait/destructor barrier, injected start/write failure, filesystem open/rename failure, validation/key binding, fresh-session restart contract\n";
}
