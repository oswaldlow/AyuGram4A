#include "tg3ds/app/runtime_write_job.hpp"

#include <utility>
#include "tg3ds/platform/slow_trace.hpp"

namespace tg3ds::app {
#if defined(TG3DS_TESTING)
namespace { RuntimeWriteJobHook test_hook = nullptr; }
void set_runtime_write_job_hook(RuntimeWriteJobHook hook) { test_hook = hook; }
#endif

RuntimeWriteJob::RuntimeWriteJob(std::string path, mtproto::AuthKeyId key_id,
                                 mtproto::SessionState snapshot)
    : path_(std::move(path)), key_id_(key_id), snapshot_(std::move(snapshot)) {
    if (path_.empty() || !snapshot_.initialized()) {
        result_.error = "runtime worker requires a path and initialized session";
        done_.store(true, std::memory_order_release);
        return;
    }
#if defined(TG3DS_TESTING)
    if (test_hook && !test_hook("start", path_.c_str())) {
        result_.error = "runtime worker start failed (injected)";
        done_.store(true, std::memory_order_release);
        return;
    }
#endif
    pthread_attr_t attributes;
    int error = pthread_attr_init(&attributes);
    if (error == 0) {
        error = pthread_attr_setstacksize(&attributes, 256 * 1024);
        if (error == 0) error = pthread_create(&thread_, &attributes, &run, this);
        pthread_attr_destroy(&attributes);
    }
    started_ = error == 0;
    if (!started_) {
        result_.error = "runtime worker could not start (" + std::to_string(error) + ")";
        done_.store(true, std::memory_order_release);
    }
}

RuntimeWriteJob::~RuntimeWriteJob() { wait(); }
bool RuntimeWriteJob::done() const { return done_.load(std::memory_order_acquire); }
const RuntimeWriteResult* RuntimeWriteJob::result() const { return done() ? &result_ : nullptr; }
void RuntimeWriteJob::wait() {
    if (started_) {
        pthread_join(thread_, nullptr);
        started_ = false;
    }
}
void* RuntimeWriteJob::run(void* context) {
    platform::ScopedSlowTrace timing("runtime-worker-save");
    auto& job = *static_cast<RuntimeWriteJob*>(context);
#if defined(TG3DS_TESTING)
    if (test_hook && !test_hook("write", job.path_.c_str())) {
        job.result_.error = "runtime write failed (injected)";
        job.done_.store(true, std::memory_order_release);
        return nullptr;
    }
#endif
    job.result_.saved = mtproto::save_session_state(job.path_, job.key_id_, job.snapshot_, job.result_.error);
    job.done_.store(true, std::memory_order_release);
    return nullptr;
}

} // namespace tg3ds::app
