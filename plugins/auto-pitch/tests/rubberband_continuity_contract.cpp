// Prepared BQ resamplers must reset to fresh audio without allocating a new
// fixed-ratio filter. The full plugin's allocator hook separately covers malloc.
#include "src/common/BQResampler.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <vector>

namespace {
std::atomic<bool> countAllocations { false };
std::atomic<unsigned> allocations { 0 };
}

void* operator new(std::size_t n) {
    if (countAllocations.load(std::memory_order_relaxed)) ++allocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }

int main()
{
    using BQ = RubberBand::BQResampler;
    bool all = true;
    for (int channels : {1, 2}) for (double ratio : {1.0, 48000.0/44100.0, 44100.0/48000.0}) {
        BQ::Parameters parameters;
        parameters.quality = BQ::Best;
        parameters.dynamism = BQ::RatioMostlyFixed;
        parameters.ratioChange = BQ::SuddenRatioChange;
        BQ reused(parameters, channels), fresh(parameters, channels);
        std::vector<float> input(128*channels), a(1024*channels), b(1024*channels);
        for (int n=0;n<128;++n) for (int ch=0;ch<channels;++ch)
            input[n*channels+ch] = float(0.2*std::sin((n+37*ch)*0.03));
        for (int i=0;i<20;++i)
            reused.resampleInterleaved(a.data(),1024,input.data(),128,ratio,false);
        allocations = 0;
        countAllocations = true;
        for (int i=0;i<100;++i) {
            reused.reset();
            reused.resampleInterleaved(a.data(),1024,input.data(),128,ratio,false);
        }
        countAllocations = false;
        bool equal = true, finite = true;
        reused.reset();
        for (int i=0;i<20;++i) {
            int na = reused.resampleInterleaved(a.data(),1024,input.data(),128,ratio,false);
            int nb = fresh.resampleInterleaved(b.data(),1024,input.data(),128,ratio,false);
            equal &= na == nb;
            for (int n=0;n<na*channels;++n) {
                finite &= std::isfinite(a[n]);
                if (n < nb*channels) equal &= a[n] == b[n];
            }
        }
        const bool pass = allocations.load() == 0 && equal && finite;
        std::printf("%s channels=%d ratio=%.12f prepared_reset_new_allocations=%u fresh_equal=%d finite=%d\n",
                    pass?"PASS":"FAIL",channels,ratio,allocations.load(),equal,finite);
        all &= pass;
    }
    return all ? 0 : 1;
}
