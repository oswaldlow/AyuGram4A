#include "tg3ds/ui/media_cpu.hpp"
#include "tg3ds/ui/avatar_pixels.hpp"
#include "tg3ds/ui/gif_player.hpp"
#include "tg3ds/platform/slow_trace.hpp"

#include <array>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>
#include <sys/stat.h>
#ifdef __3DS__
#include <3ds.h>
#else
#include <condition_variable>
#include <thread>
#endif

namespace tg3ds::ui {
namespace {
constexpr std::size_t kJobs = 4;
constexpr std::size_t kPresentationJobs = 3;
constexpr std::size_t kTgsSlots = 8;
constexpr std::size_t kMaxJobBytes = 2U * 1024U * 1024U;
enum class State { Empty, Queued, Running, Cancelled, Ready };
struct Record { State state=State::Empty; std::uint64_t token=0; MediaCpuJob job; MediaCpuResult result; };
struct Scene { std::unique_ptr<TgsPlayer> player; std::uint64_t generation=0; };
bool validation(MediaCpuKind kind) {
    return kind == MediaCpuKind::ValidateImageMemory ||
           kind == MediaCpuKind::ValidateImageFile || kind == MediaCpuKind::ValidateTgs ||
           kind == MediaCpuKind::ValidateAudioFile || kind == MediaCpuKind::AppendFile;
}
const char* trace_stage(MediaCpuKind kind) {
    switch(kind) {
        case MediaCpuKind::DecodeAvatarFile:return "worker-avatar/load";
        case MediaCpuKind::DecodeAvatarMemory:return "worker-avatar/decode";
        case MediaCpuKind::DecodeMemory:return "worker-image/bytes";
        case MediaCpuKind::DecodeFile:return "worker-image/file";
        case MediaCpuKind::DecodePhotoFile:return "worker-image/photo";
        case MediaCpuKind::ValidateImageMemory:return "worker-validate/image-bytes";
        case MediaCpuKind::ValidateImageFile:return "worker-validate/image-file";
        case MediaCpuKind::ValidateTgs:return "worker-validate/tgs";
        case MediaCpuKind::RenderTgs:return "worker-tgs/job";
        case MediaCpuKind::AppendFile:return "worker-file/append";
        case MediaCpuKind::ValidateAudioFile:return "worker-validate/audio";
        case MediaCpuKind::DecodeImageFileRange:return "worker-image/pack-range";
        case MediaCpuKind::RenderGif:return "worker-gif/job";
    }
    return "worker-media/unknown";
}
bool append_file(const MediaCpuJob& job) {
    struct stat info{};
    const std::int64_t size = stat(job.path.c_str(), &info) == 0 &&
        S_ISREG(info.st_mode) && info.st_size >= 0 ? info.st_size : -1;
    if (job.offset < 0 || (job.offset == 0 ? size > 0 : size != job.offset)) return false;
    FILE* file = std::fopen(job.path.c_str(), job.offset == 0 ? "wb" : "ab");
    if (!file) return false;
    bool ok = std::fwrite(job.bytes.data(), 1, job.bytes.size(), file) == job.bytes.size();
    if (std::fflush(file) != 0) ok = false;
    if (std::fclose(file) != 0) ok = false;
    return ok;
}
bool audio_header(const std::string& path) {
    FILE* file=std::fopen(path.c_str(),"rb");
    if(!file)return false;
    std::array<unsigned char,4096> bytes{};
    const auto count=std::fread(bytes.data(),1,bytes.size(),file);
    const bool read_ok=!std::ferror(file);
    std::fclose(file);
    constexpr std::array<unsigned char,4> ogg={'O','g','g','S'};
    constexpr std::array<unsigned char,8> opus={'O','p','u','s','H','e','a','d'};
    return read_ok && count>=opus.size() && std::equal(ogg.begin(),ogg.end(),bytes.begin()) &&
           std::search(bytes.begin(),bytes.begin()+count,opus.begin(),opus.end())!=bytes.begin()+count;
}
std::uint64_t micros() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
class Worker {
    std::mutex mutex_;
    std::array<Record,kJobs> records_{};
    std::array<std::uint64_t,kTgsSlots> retired_{};
    std::uint64_t gif_retired_=0;
    bool retire_pending_=false, stopping_=false, started_=false;
    std::uint64_t serial_=0;
#ifdef __3DS__
    Thread thread_=nullptr;
    LightEvent wake_{};
    LightEvent done_{};
#else
    std::thread thread_;
    std::condition_variable wake_;
    std::condition_variable done_;
#endif
    void signal() {
#ifdef __3DS__
        LightEvent_Signal(&wake_);
#else
        wake_.notify_one();
#endif
    }
    void signal_done() {
#ifdef __3DS__
        LightEvent_Signal(&done_);
#else
        done_.notify_all();
#endif
    }
    bool start() {
        if(started_) return true;
        stopping_=false;
#ifdef __3DS__
        LightEvent_Init(&wake_,RESET_ONESHOT);
        LightEvent_Init(&done_,RESET_ONESHOT);
        thread_=threadCreate([](void* self){static_cast<Worker*>(self)->run();},
                             this,384U*1024U,0x3E,0,false);
        if(!thread_) return false;
#else
        thread_=std::thread([this]{run();});
#endif
        started_=true;return true;
    }
    MediaCpuResult perform(MediaCpuJob& job,std::array<Scene,kTgsSlots>& scenes,
                           std::unique_ptr<GifPlayer>& gif, std::uint64_t& gif_generation) {
        platform::ScopedSlowTrace trace(trace_stage(job.kind));
        MediaCpuResult result;
        switch(job.kind) {
            case MediaCpuKind::DecodeImageFileRange: {
                FILE* file=std::fopen(job.path.c_str(),"rb");
                if(!file)break;
                std::vector<std::uint8_t> bytes(job.length);
                const bool read=std::fseek(file,static_cast<long>(job.offset),SEEK_SET)==0 &&
                    std::fread(bytes.data(),1,bytes.size(),file)==bytes.size();
                std::fclose(file);
                result.ok=read && decode_image_scaled(bytes,job.dimension,result.image);
                break;
            }
            case MediaCpuKind::RenderGif: {
                if(gif_generation!=job.gif_generation) {
                    platform::ScopedSlowTrace load_trace("worker-gif/open");
                    gif.reset(new(std::nothrow) GifPlayer());gif_generation=job.gif_generation;
                    if(!gif || !gif->load_file(job.path,result.error)){gif.reset();break;}
                }
                if(!gif)break;
                result.ok=gif->next_frame(result.image,result.error);
                if(!result.ok && result.error.empty() && gif->restart())
                    result.ok=gif->next_frame(result.image,result.error);
                result.frame_delay_ms=std::max(67,gif->delay_ms());
                break;
            }

            case MediaCpuKind::DecodeAvatarFile:
                result.ok=load_avatar_pixels(job.path,job.avatar_key,result.image);break;
            case MediaCpuKind::DecodeAvatarMemory:
                result.ok=job.avatar_key.valid()&&decode_avatar_image(job.bytes,result.image);
                if(result.ok) { mask_avatar_pixels(result.image);result.avatar_saved=save_avatar_pixels(job.path,job.avatar_key,result.image); }
                break;
            case MediaCpuKind::AppendFile:
                result.ok=append_file(job);break;
            case MediaCpuKind::ValidateAudioFile:
                result.ok=audio_header(job.path);break;
            case MediaCpuKind::DecodeMemory:
            case MediaCpuKind::ValidateImageMemory:
                result.ok=decode_image_scaled(job.bytes,job.dimension,result.image);break;
            case MediaCpuKind::DecodeFile:
            case MediaCpuKind::ValidateImageFile:
                result.ok=decode_image_file_scaled(job.path,job.dimension,result.image);break;
            case MediaCpuKind::DecodePhotoFile:
                result.ok=decode_photo_file(job.path,result.image);break;
            case MediaCpuKind::ValidateTgs:
                result.ok=validate_tgs_file(job.path,result.error);break;
            case MediaCpuKind::RenderTgs: {
                if(job.tgs_slot>=scenes.size() || job.tgs_generation==0) break;
                auto& scene=scenes[job.tgs_slot];
                if(scene.generation!=job.tgs_generation) {
                    platform::ScopedSlowTrace load_trace("worker-tgs/open");
                    scene.player.reset();scene.generation=job.tgs_generation;
                    const auto start_us=micros();
                    scene.player.reset(new(std::nothrow) TgsPlayer());
                    if(!scene.player || !scene.player->load_file(job.path,job.dimension,result.error)) {
                        scene.player.reset();break;
                    }
                    result.tgs_loaded=true;result.load_us=micros()-start_us;
                }
                if(!scene.player) break;
                result.metadata=scene.player->metadata();
                const auto start_us=micros();
                platform::ScopedSlowTrace render_trace("worker-tgs/raster");
                result.ok=scene.player->render_frame(job.frame,result.image,result.error);
                result.render_us=micros()-start_us;
                break;
            }
        }
        // Validation keeps cheap dimensions for promotion metadata, but its
        // potentially large pixel buffer is released here on the worker.
        if(validation(job.kind)) std::vector<std::uint32_t>().swap(result.image.pixels);
        if(!result.ok && result.error.empty()) result.error="Media could not be decoded";
        return result;
    }
    void run() {
        // Only this thread creates, renders and destroys these ThorVG scenes.
        std::array<Scene,kTgsSlots> scenes;
        std::unique_ptr<GifPlayer> gif;std::uint64_t gif_generation=0;
        for(;;) {
            std::size_t selected=kJobs;
            std::array<std::uint64_t,kTgsSlots> retired;
            std::uint64_t gif_retired=0;
            MediaCpuJob job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                const auto work=[this]{
                    if(stopping_ || retire_pending_) return true;
                    for(const auto& r:records_) if(r.state==State::Queued)return true;
                    return false;
                };
#ifdef __3DS__
                while(!work()) {lock.unlock();LightEvent_Wait(&wake_);lock.lock();}
#else
                wake_.wait(lock,work);
#endif
                if(stopping_) break;
                retired=retired_;gif_retired=gif_retired_;retire_pending_=false;
                for(std::size_t i=0;i<kJobs;++i) {
                    const auto& r=records_[i];if(r.state!=State::Queued)continue;
                    if(selected==kJobs ||
                       (validation(r.job.kind) && !validation(records_[selected].job.kind)) ||
                       (validation(r.job.kind)==validation(records_[selected].job.kind) && r.token<records_[selected].token)) selected=i;
                }
                if(selected!=kJobs){records_[selected].state=State::Running;job=std::move(records_[selected].job);}
            }
            for(std::size_t i=0;i<kTgsSlots;++i)
                if(scenes[i].generation<=retired[i]) scenes[i].player.reset();
            if(gif_generation<=gif_retired)gif.reset();
            if(selected==kJobs)continue;
            MediaCpuResult result;
            if((job.kind!=MediaCpuKind::RenderTgs || job.tgs_generation>retired[job.tgs_slot]) &&
               (job.kind!=MediaCpuKind::RenderGif || job.gif_generation>gif_retired))
                result=perform(job,scenes,gif,gif_generation);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                auto& record=records_[selected];
                if(stopping_ || record.state==State::Cancelled) record={};
                else {record.result=std::move(result);record.state=State::Ready;}
                signal_done();
            }
        }
    }
public:
    ~Worker(){stop();}
    std::uint64_t submit(MediaCpuJob& job) {
        if(job.bytes.size()>kMaxJobBytes ||
           (job.kind==MediaCpuKind::DecodeImageFileRange && (job.offset<0 ||
                job.offset>std::numeric_limits<long>::max() || job.length==0 || job.length>kMaxJobBytes)) ||
           (job.kind==MediaCpuKind::RenderGif && job.gif_generation==0) ||
           (job.kind==MediaCpuKind::AppendFile && (job.bytes.size()>1024U*1024U ||
                job.offset<0 || job.offset>std::numeric_limits<std::int64_t>::max()-
                    static_cast<std::int64_t>(job.bytes.size()))) ||
           (job.kind==MediaCpuKind::RenderTgs && (job.tgs_slot>=kTgsSlots || job.tgs_generation==0)))return 0;
        std::lock_guard<std::mutex> lock(mutex_);
        if(stopping_)return 0;
        if(!validation(job.kind)) {
            std::size_t presentation=0;
            for(const auto& r:records_)
                if(r.state!=State::Empty && !validation(r.job.kind))++presentation;
            if(presentation>=kPresentationJobs)return 0;
        }
        for(auto& r:records_) if(r.state==State::Empty) {
            if(!start())return 0;
            r.token=++serial_;r.job=std::move(job);r.state=State::Queued;signal();return r.token;
        }
        return 0;
    }
    bool take(std::uint64_t token,MediaCpuResult& result) {
        if(!token)return false;
        std::lock_guard<std::mutex> lock(mutex_);
        for(auto& r:records_)if(r.token==token && r.state==State::Ready){result=std::move(r.result);r={};return true;}
        return false;
    }
    void cancel(std::uint64_t token) {
        if(!token)return;
        std::lock_guard<std::mutex> lock(mutex_);
        for(auto& r:records_)if(r.token==token){if(r.state==State::Running)r.state=State::Cancelled;else if(r.state!=State::Cancelled)r={};return;}
    }
    void cancel_and_wait(std::uint64_t token) {
        if(!token)return;
        std::unique_lock<std::mutex> lock(mutex_);
        for(auto& r:records_)if(r.token==token) {
            if(r.state!=State::Running && r.state!=State::Cancelled){r={};return;}
            r.state=State::Cancelled;
            const auto completed=[&r,token]{return r.token!=token || r.state==State::Empty;};
#ifdef __3DS__
            while(!completed()){lock.unlock();LightEvent_Wait(&done_);lock.lock();}
#else
            done_.wait(lock,completed);
#endif
            return;
        }
    }
    void retire(std::size_t slot,std::uint64_t generation) {
        if(slot>=kTgsSlots)return;
        std::lock_guard<std::mutex> lock(mutex_);
        if(generation>retired_[slot])retired_[slot]=generation;
        retire_pending_=true;if(started_)signal();
    }
    void retire_gif(std::uint64_t generation) {
        std::lock_guard<std::mutex> lock(mutex_);
        gif_retired_=std::max(gif_retired_,generation);retire_pending_=true;if(started_)signal();
    }
    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if(!started_)return;
            stopping_=true;signal();
        }
#ifdef __3DS__
        threadJoin(thread_,U64_MAX);threadFree(thread_);thread_=nullptr;
#else
        thread_.join();
#endif
        std::lock_guard<std::mutex> lock(mutex_);
        for(auto& r:records_)r={};
        signal_done();
        started_=false;stopping_=false;retire_pending_=false;
        // Serial and retirement watermarks remain monotonic across restarts.
    }
};
Worker& worker(){static Worker value;return value;}
}
std::uint64_t submit_media_cpu_job(MediaCpuJob job){return worker().submit(job);}
std::uint64_t try_submit_media_cpu_job(MediaCpuJob& job){return worker().submit(job);}
bool take_media_cpu_result(std::uint64_t token,MediaCpuResult& result){return worker().take(token,result);}
void cancel_media_cpu_job(std::uint64_t token){worker().cancel(token);}
void cancel_media_cpu_job_and_wait(std::uint64_t token){worker().cancel_and_wait(token);}
void release_media_cpu_tgs(std::size_t slot,std::uint64_t generation){worker().retire(slot,generation);}
void release_media_cpu_gif(std::uint64_t generation){worker().retire_gif(generation);}
void shutdown_media_cpu(){worker().stop();}
} // namespace tg3ds::ui
