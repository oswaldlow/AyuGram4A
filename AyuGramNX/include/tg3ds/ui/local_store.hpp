#pragma once
#include <cstddef>
#include <functional>
#include <cstdint>
#include <string>
#include <vector>
namespace tg3ds::ui {
using LocalStoreValidator = std::function<bool(const std::vector<std::uint8_t>&)>;
bool load_local_store(const std::string& path,std::size_t maximum,
    LocalStoreValidator validate,std::vector<std::uint8_t>& bytes);
bool save_local_store(const std::string& path,std::size_t maximum,
    LocalStoreValidator validate,const std::vector<std::uint8_t>& bytes);
// Remove recovery generations before the primary so an interrupted explicit
// clear cannot promote an older generation on the next load.
bool clear_local_store(const std::string& path);
#if defined(TG3DS_TESTING)
using LocalStoreFileHook = bool (*)(const char*,const std::string&,const std::string&);
void set_local_store_file_hook(LocalStoreFileHook hook);
#endif
}
