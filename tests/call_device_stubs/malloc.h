#pragma once
#include <cstdlib>
inline void* memalign(std::size_t alignment, std::size_t size) {
    void* result = nullptr;
    return posix_memalign(&result, alignment, size) == 0 ? result : nullptr;
}
