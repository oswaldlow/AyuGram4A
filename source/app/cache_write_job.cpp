#include "tg3ds/app/cache_write_job.hpp"

#include <sys/stat.h>
#include <utility>

namespace tg3ds::app::cache {

WriteJob::WriteJob(std::string path, std::int64_t account,
                   DialogCacheSnapshot snapshot)
    : path_(std::move(path)), account_(account), snapshot_(std::move(snapshot)) {
    if (path_.empty() || account_ <= 0) {
        result_.error = "dialog cache worker requires a path and account";
        done_.store(true, std::memory_order_release);
        return;
    }
    // pthread reports resource failure without throwing on the no-exceptions
    // 3DS build. Keep the failure observable as an uncommitted generation.
    pthread_attr_t attributes;
    int error = pthread_attr_init(&attributes);
    if (error == 0) {
        error = pthread_attr_setstacksize(&attributes, 256 * 1024);
        if (error == 0) error = pthread_create(&thread_, &attributes, &run, this);
        pthread_attr_destroy(&attributes);
    }
    started_ = error == 0;
    if (!started_) {
        result_.error = "dialog cache worker could not start (" + std::to_string(error) + ")";
        done_.store(true, std::memory_order_release);
    }
}

WriteJob::~WriteJob() { wait(); }

bool WriteJob::done() const { return done_.load(std::memory_order_acquire); }

const WriteResult* WriteJob::result() const { return done() ? &result_ : nullptr; }

void WriteJob::wait() {
    if (started_) {
        pthread_join(thread_, nullptr);
        started_ = false;
    }
}

void* WriteJob::run(void* context) {
    auto& job = *static_cast<WriteJob*>(context);
    job.result_.saved = save_dialog_cache(job.path_, job.account_, job.snapshot_, job.result_.error);
    if (job.result_.saved) {
        struct stat metadata{};
        if (::stat(job.path_.c_str(), &metadata) == 0 &&
            S_ISREG(metadata.st_mode) && metadata.st_size >= 0)
            job.result_.file_bytes = static_cast<std::int64_t>(metadata.st_size);
    }
    job.done_.store(true, std::memory_order_release);
    return nullptr;
}

} // namespace tg3ds::app::cache
