#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>
#include "Allocators.h"
#include "VectorOps.h"
#define private public
#include "BQResampler.h"
#undef private
#include "AllocationAudit.h"

using RubberBand::BQResampler;
static std::uint64_t hashFloat(std::uint64_t h,float x) {
    std::uint32_t bits;std::memcpy(&bits,&x,sizeof(bits));
    for(int i=0;i<4;++i){h^=(bits>>(8*i))&255u;h*=1099511628211ULL;}return h;
}
int main() {
    sattari_allocation_audit_prepare();
    AllocationSnapshot empty;
    sattari_allocation_audit_begin();
    sattari_allocation_audit_end(&empty);
    const bool negativePassed=empty.allocations==0&&empty.frees==0;
    std::printf("%s CONTROL empty allocations=%llu frees=%llu\n",negativePassed?"PASS":"FAIL",empty.allocations,empty.frees);
    if(!negativePassed)return 2;
    sattari_allocation_audit_begin();
    void* control=std::malloc(37);asm volatile("" : : "r"(control) : "memory");std::free(control);
    AllocationSnapshot positive;sattari_allocation_audit_end(&positive);
    const bool positivePassed=positive.allocations>0&&positive.nonNullFrees>0;
    std::printf("%s CONTROL malloc_free allocations=%llu frees=%llu\n",positivePassed?"PASS":"FAIL",positive.allocations,positive.frees);
    if(!positivePassed)return 2;
    std::uint64_t totalAlloc=0,totalFree=0;int cases=0;bool allFinite=true,allValid=true;
    for(double rate:{44100.,48000.,96000.})for(auto quality:{BQResampler::Fastest,BQResampler::FastestTolerable,BQResampler::Best})for(int channels:{1,2})for(int copy:{0,1,2}) {
        BQResampler::Parameters p;p.quality=quality;p.dynamism=BQResampler::RatioOftenChanging;p.referenceSampleRate=rate;p.ratioChange=BQResampler::SmoothRatioChange;
        BQResampler source(p,channels);
        std::array<float,128> input{};std::array<float,1024> output{};
        for(int i=0;i<64;++i)for(int c=0;c<channels;++c)input[(size_t)(i*channels+c)]=(float)(.2*std::sin(2*3.14159265358979323846*(131.+67*c)*i/rate));
        if(copy==2)for(int i=0;i<8;++i)source.resampleInterleaved(output.data(),512,input.data(),64,1.0,false);
        std::unique_ptr<BQResampler> cloned;if(copy)cloned.reset(new BQResampler(source));
        BQResampler& resampler=copy?*cloned:source;
        const int q=resampler.m_qparams.rational_max;
        const double near=(double(q)+1.)/q;
        std::vector<double> ratios {1.,near,std::nextafter(near,2.),near,1.,.5,2.,std::pow(2.,1./12.),std::pow(2.,-1./12.),1.234567,.812345};
        unsigned rng=0x145821u;
        for(int i=0;i<64;++i){rng=rng*1664525u+1013904223u;ratios.push_back(std::exp2(2.*double(rng)/4294967295.-1.));}
        const auto aBefore=resampler.m_state_a.phase_info.capacity(),bBefore=resampler.m_state_b.phase_info.capacity();
        std::uint64_t allocations=0,frees=0,hash=1469598103934665603ULL;int produced=0;bool finite=true,valid=true;
        for(size_t r=0;r<ratios.size();++r)for(int repeat=0;repeat<8;++repeat) {
            sattari_allocation_audit_begin();
            if((r==12||r==40)&&repeat==0)resampler.reset();
            const int n=resampler.resampleInterleaved(output.data(),512,input.data(),64,ratios[r],false);
            AllocationSnapshot s;sattari_allocation_audit_end(&s);allocations+=s.allocations;frees+=s.frees;
            // Validate the returned frame count before indexing the fixed buffer.
            if(n<0||n>512){valid=false;continue;}
            for(int i=0;i<n*channels;++i){finite=finite&&std::isfinite(output[(size_t)i]);hash=hashFloat(hash,output[(size_t)i]);}
            produced+=n;
        }
        valid=valid&&produced>0;
        totalAlloc+=allocations;totalFree+=frees;++cases;allFinite=allFinite&&finite;allValid=allValid&&valid;
        const bool passed=allocations==0&&frees==0&&finite&&valid;
        std::printf("%s CASE rate=%.0f quality=%d channels=%d copy=%d allocations=%llu frees=%llu phase_a_before=%zu phase_a_after=%zu phase_b_before=%zu phase_b_after=%zu frames=%d hash=%016llx finite=%d valid=%d\n",passed?"PASS":"FAIL",rate,int(quality),channels,copy,allocations,frees,aBefore,resampler.m_state_a.phase_info.capacity(),bBefore,resampler.m_state_b.phase_info.capacity(),produced,hash,int(finite),int(valid));
    }
    std::printf("SUMMARY cases=%d allocations=%llu frees=%llu finite=%d valid=%d\n",cases,totalAlloc,totalFree,int(allFinite),int(allValid));
    return cases==54&&totalAlloc==0&&totalFree==0&&allFinite&&allValid?0:1;
}
