#include "tg3ds/ui/recent_emoji.hpp"
#include "tg3ds/ui/local_store.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unistd.h>
int main() {
 using namespace tg3ds::ui;
 char pattern[]="/tmp/tg3ds-recent-XXXXXX";const char* dir=mkdtemp(pattern);assert(dir);
 const std::string path=std::string(dir)+"/account1";
 RecentEmoji recent,loaded;
 for(const auto* emoji:{"😀","😃","😂","😎","👍","🙏","🔥","❤","🎉","🚀"})assert(remember_emoji(recent,emoji));
 assert(recent.size()==8&&recent.front()=="🚀"&&recent.back()=="😂");
 assert(!remember_emoji(recent,"🚀"));assert(remember_emoji(recent,"🔥"));
 assert(recent.front()=="🔥"&&recent.size()==8);
 assert(!remember_emoji(recent,"bad\nvalue"));assert(!remember_emoji(recent,std::string(1,'\xff')));
 assert(remember_emoji(recent,"👨‍👩‍👧‍👦"));assert(save_recent_emoji(path,recent));
 assert(load_recent_emoji(path,loaded)&&loaded==recent);
 const auto before=recent;assert(remember_emoji(recent,"✨"));
 set_local_store_file_hook([](const char*,const std::string&,const std::string&){return false;});
 assert(!save_recent_emoji(path,recent));set_local_store_file_hook(nullptr);
 assert(load_recent_emoji(path,loaded)&&loaded==before);
 assert(save_recent_emoji(path,recent));assert(load_recent_emoji(path,loaded)&&loaded==recent);
 assert(!load_recent_emoji(std::string(dir)+"/account2",loaded)&&loaded.empty());
 {std::ofstream broken(path,std::ios::binary|std::ios::trunc);broken<<"corrupt";}
 assert(load_recent_emoji(path,loaded)&&loaded==before);
 assert(save_recent_emoji(path,{}));assert(load_recent_emoji(path,loaded)&&loaded.empty());
 std::filesystem::remove_all(dir);
 std::cout<<"Recent emoji: MRU limit/dedup, Unicode, restart, account paths, failed write and corruption recovery passed\n";
}
