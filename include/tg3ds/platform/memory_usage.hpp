#pragma once
#include <algorithm>
#include <cstdint>
#include "tg3ds/platform/network.hpp"
#ifdef __3DS__
#include <3ds.h>
#include <malloc.h>
extern "C" {
extern u32 __ctru_heap_size;
extern u32 __ctru_linear_heap_size;
}
#endif

namespace tg3ds::platform {
// Application heaps are reserved up front. Committed pages alone therefore
// measure reservation, not the amount occupied by live objects/textures.
struct MemoryUsage {
    bool valid = false;
    std::uint64_t sampled_us = 0, budget = 0, committed = 0;
    std::uint64_t heap_capacity = 0, heap_live = 0, heap_free = 0;
    std::uint64_t linear_capacity = 0, linear_live = 0, linear_free = 0;
    std::uint64_t other_committed = 0, live_estimate = 0, free_estimate = 0;
    std::uint64_t sampled_peak = 0, samples = 0;
};

inline MemoryUsage account_memory(std::uint64_t budget, std::uint64_t committed,
    std::uint64_t heap_capacity, std::uint64_t heap_live,
    std::uint64_t linear_capacity, std::uint64_t linear_free) {
    MemoryUsage value;
    if (!budget || committed > budget || heap_live > heap_capacity ||
        linear_free > linear_capacity || heap_capacity > committed ||
        linear_capacity > committed - heap_capacity) return value;
    value.valid = true;
    value.budget = budget; value.committed = committed;
    value.heap_capacity = heap_capacity; value.heap_live = heap_live;
    value.heap_free = heap_capacity - heap_live;
    value.linear_capacity = linear_capacity; value.linear_free = linear_free;
    value.linear_live = linear_capacity - linear_free;
    value.other_committed = committed - heap_capacity - linear_capacity;
    value.live_estimate = value.other_committed + heap_live + value.linear_live;
    value.free_estimate = budget - value.live_estimate;
    return value;
}

// Main-thread ownership; exporters copy this plain value before background I/O.
inline MemoryUsage& memory_usage_state() { static MemoryUsage value; return value; }
inline const MemoryUsage& memory_usage() { return memory_usage_state(); }
inline void pump_memory_usage() {
#ifdef __3DS__
    static std::uint64_t next_sample = 0;
    const auto now = static_cast<std::uint64_t>(monotonic_time_microseconds());
    if (now < next_sample) return;
    next_sample = now + 1000000;
    Handle limit = 0;
    if (R_FAILED(svcGetResourceLimit(&limit, CUR_PROCESS_HANDLE))) return;
    s64 maximum = 0, committed = 0;
    ResourceLimitType type = RESLIMIT_COMMIT;
    const auto a = svcGetResourceLimitLimitValues(&maximum, limit, &type, 1);
    const auto b = svcGetResourceLimitCurrentValues(&committed, limit, &type, 1);
    svcCloseHandle(limit);
    if (R_FAILED(a) || R_FAILED(b) || maximum <= 0 || committed < 0) return;
    const auto heap = mallinfo();
    auto value = account_memory(maximum, committed, __ctru_heap_size,
        heap.uordblks, __ctru_linear_heap_size, linearSpaceFree());
    if (!value.valid) return;
    auto& previous = memory_usage_state();
    value.sampled_us = now;
    value.sampled_peak = std::max(previous.sampled_peak, value.live_estimate);
    value.samples = previous.samples + 1;
    previous = value;
#endif
}
} // namespace tg3ds::platform
