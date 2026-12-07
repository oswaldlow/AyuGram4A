#include "tg3ds/ui/animated_sticker.hpp"
#include "tg3ds/ui/tgs_loop_cache.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

int main(int argc,char** argv) {
    if(argc!=2)return 2;
    using namespace tg3ds::ui;
    using Clock=std::chrono::steady_clock;
    TgsPlayer player;std::string error;
    auto start=Clock::now();
    if(!player.load_file(argv[1],128,error)){std::fprintf(stderr,"%s\n",error.c_str());return 1;}
    const auto load_us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
    const auto meta=player.metadata();TgsLoopCache cache;
    if(!cache.initialize(meta.total_frames,meta.duration_seconds,128))return 3;
    std::vector<std::vector<std::uint32_t>> reference;
    long long raster_us=0,replay_us=0;
    for(unsigned i=0;i<cache.count();++i){
        DecodedImage image;start=Clock::now();
        if(!player.render_frame(cache.source_frame(i),image,error))return 4;
        raster_us+=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
        cache.put(i,image.pixels.data());reference.push_back(std::move(image.pixels));
    }
    if(!cache.complete())return 5;
    for(unsigned round=0;round<20;++round) for(unsigned i=0;i<cache.count();++i){
        const unsigned sample=(i*7+round)%cache.count();
        start=Clock::now();const auto* pixels=cache.get(sample);
        replay_us+=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
        if(std::memcmp(pixels,reference[sample].data(),128*128*4)!=0)return 6;
    }
    std::printf("{\"frames\":%u,\"raw_frame_bytes\":%u,\"cache_bytes_including_workspace\":%u,\"load_us_host\":%lld,\"raster_us_host_total\":%lld,\"replay_us_host_total\":%lld,\"replay_count\":%u,\"pixels_identical\":true}\n",cache.count(),cache.raw_frame_bytes(),cache.bytes(),static_cast<long long>(load_us),raster_us,replay_us,20*cache.count());
}
