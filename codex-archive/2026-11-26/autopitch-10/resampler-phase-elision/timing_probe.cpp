#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>
#include "BQResampler.h"

int main() {
    using RubberBand::BQResampler;
    for(double rate:{44100.,48000.,96000.})for(int block:{512,1024})for(int pattern=0;pattern<4;++pattern) {
        BQResampler::Parameters p;p.referenceSampleRate=rate;p.quality=BQResampler::FastestTolerable;p.dynamism=BQResampler::RatioOftenChanging;p.ratioChange=BQResampler::SmoothRatioChange;
        BQResampler b(p,1);std::vector<float> in(size_t(block),0.f),out(size_t(block*3));
        std::vector<double> callbackTimes;const int calls=int(std::ceil(10.*rate/block));callbackTimes.reserve(size_t(calls));
        for(int i=0;i<block;++i)in[size_t(i)]=float(.2*std::sin(i*.071)+.05*std::cos(i*.193));
        const double shifted=std::exp2(1./12.);
        // Prime fixed paths before measurement; moving paths still exercise
        // ratio generation and the exact rational selector on every callback.
        for(int i=0;i<8;++i)b.resampleInterleaved(out.data(),block*3,in.data(),block,pattern==1?shifted:1.,false);
        std::uint64_t hash=1469598103934665603ULL;long long samples=0;
        const auto started=std::chrono::steady_clock::now();const auto cpuStart=std::clock();
        for(int i=0;i<calls;++i) {
            const double ratio=pattern==0?1.:pattern==1?shifted:pattern==2?std::exp2(.5*std::sin(i*.017)):1.+1.e-4*std::sin(i*.031+.17);
            const auto a=std::chrono::steady_clock::now();
            const int n=b.resampleInterleaved(out.data(),block*3,in.data(),block,ratio,false);
            const auto z=std::chrono::steady_clock::now();
            callbackTimes.push_back(std::chrono::duration<double,std::milli>(z-a).count());
            for(int j=0;j<n;++j){std::uint32_t bits;std::memcpy(&bits,&out[size_t(j)],sizeof(bits));hash^=bits;hash*=1099511628211ULL;}
            samples+=n;
        }
        const double cpu=double(std::clock()-cpuStart)/CLOCKS_PER_SEC;
        const double wall=std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count();
        std::sort(callbackTimes.begin(),callbackTimes.end());
        std::printf("CASE rate=%.0f block=%d pattern=%d calls=%d audio_seconds=%.9f cpu_seconds=%.9f wall_seconds=%.9f median_ms=%.9f p99_ms=%.9f max_ms=%.9f samples=%lld hash=%016llx\n",rate,block,pattern,calls,double(calls*block)/rate,cpu,wall,callbackTimes[callbackTimes.size()/2],callbackTimes[size_t(.99*(callbackTimes.size()-1))],callbackTimes.back(),samples,hash);
    }
}
