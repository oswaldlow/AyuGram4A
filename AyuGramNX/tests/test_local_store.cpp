#include "tg3ds/ui/local_store.hpp"
#include "tg3ds/ui/draft_store.hpp"
#include "tg3ds/ui/preferences.hpp"
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>
namespace {
int boundary=0,fail_at=0,crash_at=0;
bool hook(const char* operation,const std::string&,const std::string& target) {
    ++boundary;
    if(crash_at==boundary)_exit(91);
    if(fail_at==boundary)return false;
    // Model FAT's refusal to replace an existing rename destination.
    return std::string(operation)!="rename" || !std::filesystem::exists(target);
}
bool valid(const std::vector<std::uint8_t>& bytes) {
    return bytes==std::vector<std::uint8_t>(32,'A') || bytes==std::vector<std::uint8_t>(32,'B');
}
}
int main() {
    using namespace tg3ds::ui;
    char pattern[]="/tmp/tg3ds-store-XXXXXX";
    const auto* directory=mkdtemp(pattern);assert(directory);
    const auto base=std::filesystem::path(directory);
    const std::vector<std::uint8_t> first(32,'A'),second(32,'B');
    for(int mode=0;mode<2;++mode)for(int stop=1;stop<=7;++stop) {
        set_local_store_file_hook(nullptr);
        const auto path=(base/(std::to_string(mode)+"-"+std::to_string(stop))).string();
        assert(save_local_store(path,1024,valid,first));
        boundary=0;fail_at=mode==0?stop:0;crash_at=mode==1?stop:0;
        set_local_store_file_hook(hook);
        if(mode) {
            const auto child=fork();assert(child>=0);
            if(!child){(void)save_local_store(path,1024,valid,second);_exit(0);}
            int status=0;assert(waitpid(child,&status,0)==child);assert(WIFEXITED(status));
        } else (void)save_local_store(path,1024,valid,second);
        set_local_store_file_hook(nullptr);
        std::vector<std::uint8_t> loaded;
        assert(load_local_store(path,1024,valid,loaded));assert(loaded==first || loaded==second);
    }
    // Logout removes recovery copies before the live store. Every failed
    // unlink reports failure and a later retry reaches the canonical empty
    // state, without resurrecting the older local draft.
    for (int stop=1;stop<=4;++stop) {
        set_local_store_file_hook(nullptr);
        const auto path=(base/("logout-"+std::to_string(stop))).string();
        for (const char* suffix:{"",".previous",".rejected",".tmp"}) {
            std::ofstream file(path+suffix,std::ios::binary);file.write(reinterpret_cast<const char*>(first.data()),first.size());
        }
        boundary=crash_at=0;fail_at=stop;set_local_store_file_hook(hook);
        assert(!clear_local_store(path));
        assert(std::filesystem::exists(path));
        set_local_store_file_hook(nullptr);
        assert(clear_local_store(path));
        for (const char* suffix:{"",".previous",".rejected",".tmp"}) assert(!std::filesystem::exists(path+suffix));
        std::vector<std::uint8_t> loaded;
        assert(load_local_store(path,1024,valid,loaded)&&loaded.empty());
    }
    const auto draft_path=(base/"draft").string();
    DraftMap drafts;drafts[99]={"reply",5,KeyboardLayout::Latin,{},73};
    assert(save_drafts(draft_path,drafts));
    set_local_store_file_hook(hook);fail_at=crash_at=0;
    drafts[99].text="reply updated";drafts[99].reply_to_message_id=84;
    assert(save_drafts(draft_path,drafts));
    DraftMap restored;assert(load_drafts(draft_path,restored));
    assert(restored.at(99).text=="reply updated" && restored.at(99).reply_to_message_id==84);
    assert(save_drafts(draft_path,{}));assert(load_drafts(draft_path,restored));assert(restored.empty());
    const auto account_path=(base/"account-draft").string();
    assert(save_drafts(account_path,drafts,11));
    assert(!load_drafts(account_path,restored,22));assert(restored.empty());
    assert(save_drafts(account_path,drafts,11));
    assert(save_drafts(account_path,{},22));
    assert(load_drafts(account_path,restored,22));assert(restored.empty());
    {std::ofstream corrupt(account_path,std::ios::trunc);corrupt<<"broken";}
    assert(!load_drafts(account_path,restored,22));assert(restored.empty());
    assert(save_drafts(account_path,drafts,22));
    drafts[99].text="new account version";
    assert(save_drafts(account_path,drafts,22));
    {std::ofstream corrupt(account_path,std::ios::trunc);corrupt<<"broken again";}
    assert(load_drafts(account_path,restored,22));
    assert(restored.at(99).text=="reply updated");
    assert(!load_drafts(account_path,restored,11));assert(restored.empty());
    UiPreferences preferences;preferences.pocket_mode=true;
    const auto preference_path=(base/"preferences").string();
    assert(save_preferences(preference_path,preferences));
    preferences.pocket_mode=false;preferences.notification_led=true;
    assert(save_preferences(preference_path,preferences));
    UiPreferences loaded;assert(load_preferences(preference_path,loaded));
    assert(!loaded.pocket_mode && loaded.notification_led);
    // Oversize or malformed current files recover from the validated backup
    // without allocating their declared/on-disk size.
    {std::ofstream corrupt(preference_path,std::ios::binary|std::ios::trunc);corrupt.seekp(1<<20);corrupt.put('x');}
    assert(load_preferences(preference_path,loaded));assert(loaded.pocket_mode);
    set_local_store_file_hook(nullptr);std::filesystem::remove_all(base);
    std::cout<<"FAT writes, every failure/crash boundary, draft reply, empty generation, preferences recovery PASS\n";
}
