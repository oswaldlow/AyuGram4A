#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <pthread.h>

namespace tg3ds::platform {
// The frame loop is blocked inside SWKBD. This temporarily transfers controller
// ownership to one worker. APT checkpoints take the same gate; stop joins before
// the UI can read the live model again. No rendering or applet calls on worker.
class KeyboardService {
public:
    ~KeyboardService() { stop(); }
    bool start(std::recursive_mutex& gate, std::function<void()> pump);
    void stop();
private:
    static void* run(void* self);
    pthread_t thread_{};
    bool running_ = false;
    std::atomic<bool> stopping_{false};
    std::recursive_mutex* gate_ = nullptr;
    std::function<void()> pump_;
};
}
