#include "tg3ds/platform/keyboard_service.hpp"
#include <chrono>
#include <thread>

namespace tg3ds::platform {
bool KeyboardService::start(std::recursive_mutex& gate, std::function<void()> pump) {
    if (running_) return false;
    gate_ = &gate; pump_ = std::move(pump); stopping_ = false;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) { pump_ = {}; return false; }
    const int stack_result = pthread_attr_setstacksize(&attr, 256 * 1024);
    const int result = stack_result ? stack_result : pthread_create(&thread_, &attr, &run, this);
    pthread_attr_destroy(&attr);
    running_ = result == 0;
    if (!running_) pump_ = {};
    return running_;
}
void KeyboardService::stop() {
    if (!running_) return;
    stopping_ = true;
    pthread_join(thread_, nullptr);
    running_ = false; pump_ = {}; gate_ = nullptr;
}
void* KeyboardService::run(void* context) {
    auto& self = *static_cast<KeyboardService*>(context);
    while (!self.stopping_) {
        {
            std::lock_guard<std::recursive_mutex> guard(*self.gate_);
            if (!self.stopping_) self.pump_();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return nullptr;
}
}
