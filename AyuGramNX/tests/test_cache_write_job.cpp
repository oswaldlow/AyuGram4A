#include "tg3ds/app/cache_write_job.hpp"
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <sys/wait.h>
#include <unistd.h>

namespace cache=tg3ds::app::cache;
namespace fs=std::filesystem;
namespace {
std::mutex gate;std::condition_variable condition;
bool blocked=false,release_write=false,block_write=false,fat=false;
int operations=0,fail_before=0,crash_before=0;
bool hook(const char* operation,const char*,const char* target) {
 ++operations;
 if(operations==crash_before)_exit(90);
 if(operations==fail_before)return false;
 if(block_write && std::string(operation)=="write") {
  std::unique_lock<std::mutex> lock(gate);blocked=true;condition.notify_one();
  condition.wait(lock,[]{return release_write;});
 }
 return !(fat && std::string(operation)=="rename" && fs::exists(target));
}
cache::DialogCacheSnapshot generation(cache::DialogCacheSnapshot s,int n) {
 s.histories[1][0].id=100+n;s.histories[1][0].text="generation "+std::to_string(n);
 s.update_state.pts=120+n;s.read_inbox_max_ids[1]=110+n;s.server_read_inbox_max_ids[1]=100+n;
 return s;
}
void check(const std::string& path,int n) {
 cache::DialogCacheSnapshot s;std::string error;
 assert(cache::load_dialog_cache(path,42,s,error));
 assert(s.histories[1][0].id==100+n && s.update_state.pts==120+n &&
        s.read_inbox_max_ids[1]==110+n && s.server_read_inbox_max_ids[1]==100+n);
}
void save(const std::string& path,const cache::DialogCacheSnapshot& s) {
 cache::WriteJob job(path,42,s);job.wait();const auto* result=job.result();
 assert(result && result->saved && result->error.empty());
 assert(result->file_bytes==static_cast<std::int64_t>(fs::file_size(path)));
}
}
int main(int argc,char**argv) {
 assert(argc==2);char directory[]="/tmp/tg3ds-cache-job.XXXXXX";assert(mkdtemp(directory));
 const std::string root=directory;cache::DialogCacheSnapshot seed;std::string error;
 assert(cache::load_dialog_cache(argv[1],42,seed,error));
 const auto fresh=[&](const std::string& name){
  cache::set_file_operation_hook(nullptr);const auto p=root+"/"+name;fs::create_directory(p);
  save(p+"/dialogs",generation(seed,1));save(p+"/dialogs",generation(seed,2));return p+"/dialogs";
 };
 auto path=fresh("immutable");auto snapshot=generation(seed,3);
 block_write=true;cache::set_file_operation_hook(hook);
 {
  cache::WriteJob job(path,42,snapshot);
  {std::unique_lock<std::mutex> lock(gate);assert(condition.wait_for(lock,std::chrono::seconds(2),[]{return blocked;}));}
  assert(!job.done() && job.result()==nullptr);
  snapshot.histories[1][0].id=999;snapshot.update_state.pts=999;
  // A held filesystem write never enters the polling caller or exposes a
  // partly initialized completion. There is only this job's owned generation.
  for(int i=0;i<10000;++i)assert(job.result()==nullptr);
  {std::lock_guard<std::mutex> lock(gate);release_write=true;}condition.notify_one();
  job.wait();assert(job.done() && job.result()->saved);job.wait();
 }
 block_write=false;cache::set_file_operation_hook(nullptr);check(path,3);check(path+".bak",2);
 // Destructor is a write barrier even when the owner did not explicitly wait.
 {cache::WriteJob job(path,42,generation(seed,4));}check(path,4);
 cache::WriteJob invalid("",42,seed);assert(invalid.done() && !invalid.result()->saved && !invalid.result()->error.empty());
 for(bool emulate_fat:{false,true}) {
  fat=emulate_fat;path=fresh(fat?"fat":"posix");operations=0;cache::set_file_operation_hook(hook);
  save(path,generation(seed,3));const int boundaries=operations;cache::set_file_operation_hook(nullptr);check(path,3);
  for(int at=1;at<=boundaries;++at) {
   path=fresh((fat?"fat-fail-":"posix-fail-")+std::to_string(at));operations=0;fail_before=at;cache::set_file_operation_hook(hook);
   {cache::WriteJob job(path,42,generation(seed,3));job.wait();assert(job.result());if(!job.result()->saved)assert(!job.result()->error.empty());}
   fail_before=0;cache::set_file_operation_hook(nullptr);
   cache::DialogCacheSnapshot loaded;assert(cache::load_dialog_cache(path,42,loaded,error));
   const int n=loaded.histories[1][0].id-100;assert(n==2 || n==3);check(path,n);
   path=fresh((fat?"fat-crash-":"posix-crash-")+std::to_string(at));
   const pid_t child=fork();assert(child>=0);
   if(child==0){operations=0;crash_before=at;cache::set_file_operation_hook(hook);cache::WriteJob job(path,42,generation(seed,3));job.wait();_exit(0);}
   int status=0;assert(waitpid(child,&status,0)==child && WIFEXITED(status));assert(WEXITSTATUS(status)==90);
   check(path,2);
  }
 }
 cache::set_file_operation_hook(nullptr);fs::remove_all(root);
 std::cout<<"Cache write job: immutable generation, nonblocking poll, publication, join/destructor barrier, POSIX/FAT failure/crash recovery PASS\n";
}
