#include "tg3ds/app/outbox.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>
namespace ob=tg3ds::app::outbox;namespace fs=std::filesystem;
namespace {
int operations=0,writes=0,fail_at=0,crash_at=0;bool fat=false,deny_renames=false;
bool hook(const char* op,const char*,const char* target) {
 ++operations;if(crash_at==operations)_exit(90);if(std::string(op)=="write")++writes;
 if(fail_at==operations)return false;
 return !(std::string(op)=="rename" && (deny_renames || (fat && fs::exists(target))));
}
ob::Records generation(int n) {
 ob::Record r;r.active=true;r.account_id=42;r.random_id=-900100200300LL;
 r.peer={tg3ds::mtproto::ApiPeerKind::User,123,-456};r.text="generation "+std::to_string(n);
 r.state=n%2?tg3ds::MessageState::Sending:tg3ds::MessageState::Queued;r.after_id=77;
 auto second=r;second.random_id=900100200301LL;second.text="second queued message";
 return {r,second};
}
int check(const std::string& path,int expected=0) {
 ob::Records r;std::string e;assert(ob::load(path,42,r,e));assert(r.size()==2);
 assert(r[0].random_id==-900100200300LL && r[1].random_id==900100200301LL);
 assert(r[0].after_id==77 && r[1].text=="second queued message");
 int n=std::stoi(r[0].text.substr(11));assert(n>0 && (!expected || n==expected));
 assert(r[0].state==(n%2?tg3ds::MessageState::Sending:tg3ds::MessageState::Queued));return n;
}
}
int main() {
 char temp[]="/tmp/tg3ds-outbox-commit.XXXXXX";assert(mkdtemp(temp));const std::string root=temp;std::string error;
 const auto fresh=[&](const std::string& suffix){
  ob::set_file_operation_hook(nullptr);const auto p=root+"/"+suffix;fs::create_directory(p);
  assert(ob::save(p+"/outbox",generation(1),error));assert(ob::save(p+"/outbox",generation(2),error));return p+"/outbox";
 };
 for(bool emulate_fat:{false,true}) {
  fat=emulate_fat;auto p=fresh(fat?"fat":"posix");operations=writes=0;ob::set_file_operation_hook(hook);
  assert(ob::save(p,generation(3),error));const auto count=operations;assert(writes==1);
  ob::set_file_operation_hook(nullptr);check(p,3);check(p+".bak",2);
  for(int at=1;at<=count;++at) {
   p=fresh((fat?"fat-fail-":"posix-fail-")+std::to_string(at));operations=writes=0;fail_at=at;ob::set_file_operation_hook(hook);
   const bool saved=ob::save(p,generation(3),error);if(!saved)assert(!error.empty());
   fail_at=0;ob::set_file_operation_hook(nullptr);check(p,saved?3:2);
   p=fresh((fat?"fat-crash-":"posix-crash-")+std::to_string(at));const auto child=fork();assert(child>=0);
   if(!child){operations=writes=0;crash_at=at;ob::set_file_operation_hook(hook);(void)ob::save(p,generation(3),error);_exit(0);}
   int status=0;assert(waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==90);
   check(p,2);
  }
  // The rotation source is a validated live file, not disposable temporary.
  p=fresh(fat?"fat-denied":"posix-denied");deny_renames=true;ob::set_file_operation_hook(hook);
  assert(!ob::save(p,generation(3),error));deny_renames=false;ob::set_file_operation_hook(nullptr);
  check(p,2);check(p+".bak",1);
 }
 auto p=fresh("corrupt");{std::ofstream(p)<<"damaged primary";}
 writes=0;ob::set_file_operation_hook(hook);assert(!ob::save(p,generation(3),error));assert(writes==0);ob::set_file_operation_hook(nullptr);
 check(p+".bak",1);check(p,1);assert(fs::exists(p+".corrupt"));
 p=fresh("foreign");auto other=generation(3);for(auto& r:other)r.account_id=99;
 writes=0;ob::set_file_operation_hook(hook);assert(!ob::save(p,other,error));assert(writes==0);ob::set_file_operation_hook(nullptr);check(p,2);
 p=fresh("invalid");other=generation(3);tg3ds::mtproto::ApiTextEntity invalid;
 invalid.kind=tg3ds::mtproto::ApiTextEntityKind::Bold;invalid.offset=9999;invalid.length=1;other[0].entities.push_back(invalid);
 writes=0;ob::set_file_operation_hook(hook);assert(!ob::save(p,other,error));assert(writes==0);ob::set_file_operation_hook(nullptr);check(p,2);
 fs::remove_all(root);
 std::cout<<"Outbox commit: one full write, POSIX/FAT rotation, every write/rename failure/crash boundary, source preservation, account/corrupt/invalid protection PASS\n";
}
