#include "tg3ds/ui/local_store.hpp"
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <sys/stat.h>
namespace tg3ds::ui {
namespace {
#if defined(TG3DS_TESTING)
LocalStoreFileHook file_hook=nullptr;
#endif
bool allow(const char* op,const std::string& path,const std::string& target={}) {
#if defined(TG3DS_TESTING)
    if(file_hook && !file_hook(op,path,target)){errno=EIO;return false;}
#else
    (void)op;(void)path;(void)target;
#endif
    return true;
}
bool exists(const std::string& path) {struct stat value{};return stat(path.c_str(),&value)==0;}
bool remove_file(const std::string& path) {
    return allow("remove",path) && (std::remove(path.c_str())==0 || errno==ENOENT);
}
bool rename_file(const std::string& from,const std::string& to) {
    return allow("rename",from,to) && std::rename(from.c_str(),to.c_str())==0;
}
bool read_valid(const std::string& path,std::size_t maximum,LocalStoreValidator validate,
    std::vector<std::uint8_t>& bytes) {
    bytes.clear();
    std::ifstream input(path,std::ios::binary|std::ios::ate);
    if(!input)return false;
    const auto size=input.tellg();
    if(size<=0 || static_cast<std::uint64_t>(size)>maximum)return false;
    bytes.resize(static_cast<std::size_t>(size));input.seekg(0);
    input.read(reinterpret_cast<char*>(bytes.data()),size);
    if(!input || !validate(bytes)){bytes.clear();return false;}
    return true;
}
}
#if defined(TG3DS_TESTING)
void set_local_store_file_hook(LocalStoreFileHook hook){file_hook=hook;}
#endif
bool load_local_store(const std::string& path,std::size_t maximum,LocalStoreValidator validate,
    std::vector<std::uint8_t>& bytes) {
    if(path.empty()){bytes.clear();return true;}
    if(read_valid(path,maximum,validate,bytes))return true;
    if(read_valid(path+".previous",maximum,validate,bytes))return true;
    bytes.clear();return !exists(path) && !exists(path+".previous");
}
bool save_local_store(const std::string& path,std::size_t maximum,LocalStoreValidator validate,
    const std::vector<std::uint8_t>& bytes) {
    if(path.empty() || bytes.empty() || bytes.size()>maximum || !validate(bytes))return false;
    std::vector<std::uint8_t> old;
    const bool valid_primary=read_valid(path,maximum,validate,old);
    if(valid_primary && old==bytes)return true;
    const auto temporary=path+".tmp",previous=path+".previous";
    if(!allow("write",temporary))return false;
    {
        std::ofstream output(temporary,std::ios::binary|std::ios::trunc);
        if(!output)return false;
        output.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());output.flush();
        if(!output)return false;
        output.close();if(!output || !allow("close",temporary))return false;
    }
    if(valid_primary) {
        // FAT cannot rename over a destination. At every boundary a validated
        // generation remains under the primary or recovery name.
        if(!remove_file(previous) || !rename_file(path,previous))return false;
    } else if(exists(path)) {
        // Retain corrupt input for recovery instead of promoting it over a
        // validated previous generation.
        const auto rejected=path+".rejected";
        if(!remove_file(rejected) || !rename_file(path,rejected))return false;
    }
    if(!rename_file(temporary,path)) {
        if(valid_primary)(void)rename_file(previous,path);
        return false;
    }
    return true;
}
bool clear_local_store(const std::string& path) {
    if (path.empty()) return true;
    bool cleared = true;
    for (const char* suffix : {".previous", ".rejected", ".tmp"}) {
        if (!remove_file(path + suffix)) cleared = false;
    }
    return cleared && remove_file(path);
}
}
