#pragma once
#include <cstdint>
#include "tg3ds/platform/memory_usage.hpp"
#if defined(TG3DS_READ_LEDGER_TRACE)
#include <array>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <atomic>
#include <pthread.h>
#include <sys/stat.h>
#include "tg3ds/platform/network.hpp"
#endif
namespace tg3ds::platform {
#if defined(TG3DS_READ_LEDGER_TRACE)
namespace performance_detail {
struct Stage {
    std::array<char,48> name{};
    std::uint64_t count=0,total=0,maximum=0;
    std::array<std::uint64_t,12> buckets{};
};
struct Diagnostic {
    std::uint64_t timestamp=0;
    std::array<char,112> text{};
    std::int64_t value=0;
};
struct Snapshot { std::array<Diagnostic,128> diagnostics{}; std::uint64_t diagnostic_count=0; MemoryUsage memory; std::array<Stage,128> stages{}; std::uint64_t started=0,dropped=0; };
struct State {
    std::mutex mutex;
    Snapshot data, exporting;
    pthread_t writer{};
    bool started=false;
    std::atomic<bool> done{true};
    std::atomic<std::uint64_t> contended{0};
    std::uint64_t next_export=0;
};
inline State& state() { static State value; return value; }
#if defined(TG3DS_TRACE_TESTING)
inline const char* test_path=nullptr;
inline const char* test_temporary=nullptr;
inline const char* test_previous=nullptr;
inline int (*test_rename)(const char*,const char*)=nullptr;
inline int test_attr_init_error=0,test_attr_stack_error=0,test_create_error=0;
#endif
inline int rename_file(const char* from,const char* to) {
#if defined(TG3DS_TRACE_TESTING)
    if(test_rename)return test_rename(from,to);
#endif
    return std::rename(from,to);
}
inline void record(const char* name,std::uint64_t us) {
    auto& s=state();
    // Trace collection must never wait for an exporter or another producer.
    std::unique_lock<std::mutex> guard(s.mutex,std::try_to_lock);
    if(!guard.owns_lock()){s.contended.fetch_add(1,std::memory_order_relaxed);return;}
    if(!s.data.started)s.data.started=monotonic_time_microseconds();
    std::size_t length=0;
    if(name)while(length<48 && name[length])++length;
    if(!length || length==48){++s.data.dropped;return;}
    Stage* stage=nullptr;
    for(auto& item:s.data.stages) {
        if(!item.name[0] || std::strcmp(item.name.data(),name)==0) {
            stage=&item;
            if(!item.name[0])std::memcpy(item.name.data(),name,length+1);
            break;
        }
    }
    if(!stage){++s.data.dropped;return;}
    ++stage->count;stage->total+=us;if(us>stage->maximum)stage->maximum=us;
    constexpr std::uint64_t bounds[]={1000,4000,8000,16000,25000,33000,50000,100000,250000,500000,1000000};
    unsigned i=0;while(i<11&&us>bounds[i])++i;++stage->buckets[i];
}
inline bool write(const Snapshot& snapshot,
                  const char* path="sdmc:/3ds/telegram-3ds/performance-current.log",
                  const char* temporary="sdmc:/3ds/telegram-3ds/performance-current.log.tmp",
                  const char* previous="sdmc:/3ds/telegram-3ds/performance-current.log.prev") {
#if defined(TG3DS_TRACE_TESTING)
    if(test_path){path=test_path;temporary=test_temporary;previous=test_previous;}
#endif
    FILE* file=std::fopen(temporary,"wb");if(!file)return false;
    std::fprintf(file,"TG3DS-PERFORMANCE-2 build=%s %s session_us=%llu dropped=%llu\n",__DATE__,__TIME__,(unsigned long long)snapshot.started,(unsigned long long)snapshot.dropped);
    std::fputs("stage count total_us max_us buckets_us=1000,4000,8000,16000,25000,33000,50000,100000,250000,500000,1000000,inf\n",file);
    for(const auto& item:snapshot.stages)if(item.name[0]) {
        std::fprintf(file,"%s %llu %llu %llu",item.name.data(),(unsigned long long)item.count,(unsigned long long)item.total,(unsigned long long)item.maximum);
        for(auto n:item.buckets)std::fprintf(file," %llu",(unsigned long long)n);
        std::fputc('\n',file);
    }
    const auto first=snapshot.diagnostic_count>snapshot.diagnostics.size()?
        snapshot.diagnostic_count-snapshot.diagnostics.size():0;
    for(auto i=first;i<snapshot.diagnostic_count;++i) {
        const auto& event=snapshot.diagnostics[i%snapshot.diagnostics.size()];
        std::fprintf(file,"# event us=%llu %s value=%lld\n",
            (unsigned long long)event.timestamp,event.text.data(),(long long)event.value);
    }
    const auto& m=snapshot.memory;
    if(m.valid) std::fprintf(file,
        "# memory bytes sample_us=%llu budget=%llu committed=%llu heap_capacity=%llu heap_live=%llu heap_free=%llu linear_capacity=%llu linear_live=%llu linear_free=%llu other_committed=%llu live_estimate=%llu free_estimate=%llu sampled_peak=%llu samples=%llu\n",
        (unsigned long long)m.sampled_us,(unsigned long long)m.budget,(unsigned long long)m.committed,
        (unsigned long long)m.heap_capacity,(unsigned long long)m.heap_live,(unsigned long long)m.heap_free,
        (unsigned long long)m.linear_capacity,(unsigned long long)m.linear_live,(unsigned long long)m.linear_free,
        (unsigned long long)m.other_committed,(unsigned long long)m.live_estimate,(unsigned long long)m.free_estimate,
        (unsigned long long)m.sampled_peak,(unsigned long long)m.samples);
    const bool ok=std::ferror(file)==0;
    const bool closed=std::fclose(file)==0;
    if(!ok || !closed)return false;
    if(rename_file(temporary,path)==0)return true;
    // FAT may reject rename over an existing file. Keep a recoverable previous
    // generation throughout fallback promotion, including a failed rollback.
    struct stat info{};
    if(::stat(path,&info)!=0 || !S_ISREG(info.st_mode))return false;
    (void)std::remove(previous);
    if(rename_file(path,previous)!=0)return false;
    if(rename_file(temporary,path)==0)return true;
    (void)rename_file(previous,path);
    return false;
}
inline void* run(void* ptr) {
    auto& s=*static_cast<State*>(ptr);
    (void)write(s.exporting);
    s.done.store(true,std::memory_order_release);
    return nullptr;
}
}
#endif
inline void record_performance_sample(const char* stage,std::uint64_t microseconds) {
#if defined(TG3DS_READ_LEDGER_TRACE)
    performance_detail::record(stage,microseconds);
#else
    (void)stage;(void)microseconds;
#endif
}
// Bounded chronological breadcrumbs share the existing background exporter.
// Callers supply state/error labels and counters, never keys, audio or peer data.
inline void record_diagnostic_event(const char* label, std::int64_t value=0) {
#if defined(TG3DS_READ_LEDGER_TRACE)
    auto& s=performance_detail::state();
    std::unique_lock<std::mutex> guard(s.mutex,std::try_to_lock);
    if(!guard.owns_lock()){s.contended.fetch_add(1,std::memory_order_relaxed);return;}
    auto& event=s.data.diagnostics[s.data.diagnostic_count++%s.data.diagnostics.size()];
    event={};event.timestamp=monotonic_time_microseconds();event.value=value;
    if(label)for(std::size_t i=0;i+1<event.text.size()&&label[i];++i)
        event.text[i]=(label[i]>=' '&&label[i]<='~')?label[i]:'?';
#else
    (void)label;(void)value;
#endif
}
// Bounded RAM collection; background snapshots are preallocated (no throwing
// new/OOM path). Final export joins the previous writer before services close.
class ScopedSlowTrace {
public:
    explicit ScopedSlowTrace(const char* stage,const std::int64_t* accumulated=nullptr,bool enabled=true)
#if defined(TG3DS_READ_LEDGER_TRACE)
      : stage_(stage),accumulated_(accumulated),start_(enabled?(accumulated?*accumulated:monotonic_time_microseconds()):0),enabled_(enabled)
#endif
    {(void)stage;(void)accumulated;(void)enabled;}
    ~ScopedSlowTrace(){
#if defined(TG3DS_READ_LEDGER_TRACE)
        if(!enabled_)return;
        const auto end=accumulated_?*accumulated_:monotonic_time_microseconds();
        if(end>=start_)performance_detail::record(stage_,static_cast<std::uint64_t>(end-start_));
#endif
    }
    ScopedSlowTrace(const ScopedSlowTrace&)=delete;
    ScopedSlowTrace& operator=(const ScopedSlowTrace&)=delete;
private:
#if defined(TG3DS_READ_LEDGER_TRACE)
    const char* stage_;const std::int64_t* accumulated_;std::int64_t start_;bool enabled_;
#endif
};
inline void pump_performance_trace(bool final=false) {
#if defined(TG3DS_READ_LEDGER_TRACE)
    auto& s=performance_detail::state();
    const auto now=static_cast<std::uint64_t>(monotonic_time_microseconds());
    if(!final&&now<s.next_export)return;
    if(s.started) {
        if(!final&&!s.done.load(std::memory_order_acquire))return;
        // Never reuse exporting while a join failure leaves ownership unclear.
        if(pthread_join(s.writer,nullptr)!=0)return;
        s.started=false;
    }
    {
        std::lock_guard<std::mutex> guard(s.mutex);
        s.exporting=s.data;
        s.exporting.memory=memory_usage();
        s.exporting.dropped+=s.contended.load(std::memory_order_relaxed);
    }
    s.next_export=now+10000000;
    if(final){(void)performance_detail::write(s.exporting);return;}
    pthread_attr_t attributes;
    int result;
#if defined(TG3DS_TRACE_TESTING)
    result=performance_detail::test_attr_init_error;
    if(!result)
#endif
    result=pthread_attr_init(&attributes);
    if(result!=0){s.next_export=now+1000000;return;}
#if defined(TG3DS_TRACE_TESTING)
    result=performance_detail::test_attr_stack_error;
    if(!result)
#endif
    result=pthread_attr_setstacksize(&attributes,128*1024);
    if(result==0) {
        s.done.store(false,std::memory_order_relaxed);
#if defined(TG3DS_TRACE_TESTING)
        result=performance_detail::test_create_error;
        if(!result)
#endif
        result=pthread_create(&s.writer,&attributes,performance_detail::run,&s);
        if(result==0)s.started=true;
        else s.done.store(true,std::memory_order_release);
    }
    (void)pthread_attr_destroy(&attributes);
    if(result!=0)s.next_export=now+1000000;
#else
    (void)final;
#endif
}
} // namespace tg3ds::platform
