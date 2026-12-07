#pragma once

#include <atomic>
#include <cstdint>
#include <pthread.h>
#include <string>

#include "tg3ds/app/cache.hpp"

namespace tg3ds::app::cache {

struct WriteResult {
    bool saved = false;
    std::string error;
    std::int64_t file_bytes = -1;
};

// One immutable generation, one writer. The owner must finish this job before
// starting another write/clear/recovery for the same cache path. There is no
// controller/model callback and no internal queue; coalescing belongs to owner.
class WriteJob {
public:
    WriteJob(std::string path, std::int64_t account,
             DialogCacheSnapshot snapshot);
    ~WriteJob();
    WriteJob(const WriteJob&) = delete;
    WriteJob& operator=(const WriteJob&) = delete;
    WriteJob(WriteJob&&) = delete;
    WriteJob& operator=(WriteJob&&) = delete;

    bool done() const;
    // Published only after all writes/renames and result fields are complete.
    // The returned pointer remains valid until this job is destroyed.
    const WriteResult* result() const;
    // Blocking barrier for shutdown, explicit destructive actions and strict
    // checkpoints. Normal frames poll done()/result() instead.
    void wait();

private:
    static void* run(void* context);
    const std::string path_;
    const std::int64_t account_;
    const DialogCacheSnapshot snapshot_;
    pthread_t thread_{};
    bool started_ = false;
    WriteResult result_;
    std::atomic<bool> done_{false};
};

} // namespace tg3ds::app::cache
