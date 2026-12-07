#pragma once

#include <atomic>
#include <pthread.h>
#include <string>
#include "tg3ds/mtproto/session_state.hpp"

namespace tg3ds::app {

struct RuntimeWriteResult {
    bool saved = false;
    std::string error;
};

// One owned immutable checkpoint, no queue or controller callback. The owner
// must join before another write/load/remove for this path or replacing its
// account/auth key. Asynchronous checkpoints require a fresh MTProto session
// on process restart: a persisted sequence may lag packets already sent.
class RuntimeWriteJob {
public:
    RuntimeWriteJob(std::string path, mtproto::AuthKeyId key_id,
                    mtproto::SessionState snapshot);
    ~RuntimeWriteJob();
    RuntimeWriteJob(const RuntimeWriteJob&) = delete;
    RuntimeWriteJob& operator=(const RuntimeWriteJob&) = delete;
    RuntimeWriteJob(RuntimeWriteJob&&) = delete;
    RuntimeWriteJob& operator=(RuntimeWriteJob&&) = delete;
    bool done() const;
    // Null until completion. Valid until this job is destroyed.
    const RuntimeWriteResult* result() const;
    void wait();
private:
    static void* run(void* context);
    const std::string path_;
    const mtproto::AuthKeyId key_id_;
    const mtproto::SessionState snapshot_;
    pthread_t thread_{};
    bool started_ = false;
    RuntimeWriteResult result_;
    std::atomic<bool> done_{false};
};

#if defined(TG3DS_TESTING)
// Install only while no job exists. "start" runs on the owner; "write" on
// the worker. false injects failure before any filesystem operation.
using RuntimeWriteJobHook = bool (*)(const char* operation, const char* path);
void set_runtime_write_job_hook(RuntimeWriteJobHook hook);
#endif

} // namespace tg3ds::app
