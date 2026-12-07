#include "tg3ds/ui/tgs_loop_cache.hpp"
#include <cassert>
#include <limits>
#include <vector>
#include <cstdio>

int main() {
    using tg3ds::ui::TgsLoopCache;
    TgsLoopCache cache;
    assert(!cache.enabled());
    assert(!cache.initialize(180, 3, 256));
    assert(!cache.initialize(600, 10, 32));
    assert(!cache.initialize(180, std::numeric_limits<float>::quiet_NaN(), 32));
    assert(cache.initialize(180, 3, 32));
    assert(cache.count() == 45 && cache.raw_frame_bytes() == 180*1024);
    assert(cache.raw_frame_bytes()*3 == 540*1024);
    assert(cache.sample(0)==0 && cache.sample(66)==0 && cache.sample(67)==1);
    assert(cache.sample(2999)==44 && cache.sample(3000)==0 && cache.sample(6067)==1);
    for(unsigned i=0;i<45;++i) {
        assert(cache.source_frame(i)==i*4);
        assert(!cache.get(i));
        std::vector<std::uint32_t> frame(32*32, i+100);
        cache.put(i, frame.data());
        frame[0]=0;
        cache.put(i, frame.data()); // Existing frame stays immutable.
        assert(cache.get(i)[0]==i+100 && cache.get(i)[1023]==i+100);
    }
    assert(cache.complete() && cache.populated()==45);
    // Repeated loops and a large sleep gap reuse exactly the same cached data.
    for(std::uint64_t t=0;t<30000;t+=17) {
        auto i=cache.sample(t);assert(cache.get(i)[0]==i+100);
        assert(cache.get(i)==cache.get(cache.sample(t+86400000)));
    }
    TgsLoopCache large_small;
    assert(large_small.initialize(180,3,64));
    assert(large_small.raw_frame_bytes()==720*1024);
    assert(large_small.raw_frame_bytes()*6==4320*1024);
    assert(large_small.initialize(60,2,32));
    assert(large_small.count()==30 && !large_small.complete());
    assert(large_small.source_frame(29)==58);
    assert(cache.bytes()==32*32*4+45*8); // Solid frames compress to two words.
    TgsLoopCache big;
    assert(big.initialize(180,3,128));
    assert(big.count()==45 && big.raw_frame_bytes()==2880*1024);
    assert(big.raw_frame_bytes()*2+720*1024*6==10080*1024);
    std::vector<std::uint32_t> pixels(128*128);
    for(unsigned i=0;i<45;++i) {
        for(unsigned j=0;j<pixels.size();++j) pixels[j]=(i<<24)|j;
        big.put(i,pixels.data());
    }
    assert(big.complete());
    for(unsigned t=0;t<9000;t+=17) {
        auto i=big.sample(t);
        assert(big.get(i)[0]==(i<<24));
        assert(big.get(i)[16383]==((i<<24)|16383));
    }
    assert(big.bytes()==(45+1)*128*128*4); // Incompressible frames use raw storage.
    for (unsigned round=0;round<20;++round) {
        TgsLoopCache mixed;assert(mixed.initialize(180,3,128));
        std::uint32_t rng=round+1;
        for(unsigned i=0;i<45;++i) {
            for(unsigned j=0;j<pixels.size();++j) {
                rng=rng*1664525U+1013904223U;
                pixels[j]= j%97<round*4 ? rng : (j/97)%7;
            }
            mixed.put(i,pixels.data());
            assert(std::memcmp(mixed.get(i),pixels.data(),pixels.size()*4)==0);
        }
        assert(mixed.complete() && mixed.bytes()<=mixed.raw_frame_bytes()+128*128*4);
    }
    std::puts("15fps timeline, loop reuse, immutable frame storage and memory bounds PASS");
}
