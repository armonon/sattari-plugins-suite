#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "BQResampler.h"
#include "AllocationAudit.h"

using RubberBand::BQResampler;
static std::uint64_t hashBytes(std::uint64_t h,const void* data,size_t size) {
    const auto* bytes=static_cast<const unsigned char*>(data);
    for(size_t i=0;i<size;++i){h^=bytes[i];h*=1099511628211ULL;}return h;
}
int main() {
    sattari_allocation_audit_prepare();
    sattari_allocation_audit_begin();
    AllocationSnapshot empty;sattari_allocation_audit_end(&empty);
    sattari_allocation_audit_begin();
    void* control=std::malloc(37);asm volatile("" : : "r"(control) : "memory");std::free(control);
    AllocationSnapshot positive;sattari_allocation_audit_end(&positive);
    std::printf("CONTROL empty_alloc=%llu empty_free=%llu positive_alloc=%llu positive_nonnull_free=%llu\n",empty.allocations,empty.frees,positive.allocations,positive.nonNullFrees);
    if(empty.allocations||empty.frees||positive.allocations==0||positive.nonNullFrees==0)return 2;
    int cases=0,failures=0;std::uint64_t dynamicAllocations=0,dynamicFrees=0;
    for(double rate:{44100.,48000.,96000.})
    for(auto quality:{BQResampler::Fastest,BQResampler::FastestTolerable,BQResampler::Best})
    for(auto mode:{BQResampler::RatioOftenChanging,BQResampler::RatioMostlyFixed})
    for(auto transition:{BQResampler::SmoothRatioChange,BQResampler::SuddenRatioChange})
    for(int channels:{1,2})for(int block:{1,64,257,1024}) {
        BQResampler::Parameters p;p.referenceSampleRate=rate;p.quality=quality;p.dynamism=mode;p.ratioChange=transition;
        BQResampler resampler(p,channels);
        std::vector<float> input(size_t(block*channels)),output(8192);
        const int m=quality==BQResampler::Best?192000:quality==BQResampler::FastestTolerable?96000:48000;
        std::vector<double> ratios{1.,.5,2.,147./160.,160./147.,1.,.5,1.,2.};
        if(mode==BQResampler::RatioOftenChanging) {
            ratios.push_back((double(m)+1)/m);
            ratios.push_back(std::nextafter(ratios.back(),2.));
            for(int i=0;i<12;++i)ratios.push_back(std::exp2(.9*std::sin(i*.371+.13)));
        }
        std::uint64_t hash=1469598103934665603ULL,alloc=0,frees=0;int frames=0;bool finite=true,valid=true;int position=0;
        auto call=[&](double ratio,bool final,bool reset) {
            sattari_allocation_audit_begin();
            if(reset)resampler.reset();
            const int n=resampler.resampleInterleaved(output.data(),4096,final?nullptr:input.data(),final?0:block,ratio,final);
            AllocationSnapshot audit;sattari_allocation_audit_end(&audit);alloc+=audit.allocations;frees+=audit.frees;
            if(n<0||n>4096){valid=false;return n;}
            for(int i=0;i<n*channels;++i)finite&=std::isfinite(output[size_t(i)]);
            hash=hashBytes(hash,output.data(),size_t(n*channels)*sizeof(float));frames+=n;
            const double pending=resampler.getPendingOutputFrames();finite&=std::isfinite(pending);hash=hashBytes(hash,&pending,sizeof(pending));
            return n;
        };
        for(size_t r=0;r<ratios.size();++r)for(int repeat=0;repeat<4;++repeat) {
            for(int i=0;i<block;++i)for(int c=0;c<channels;++c)
                input[size_t(i*channels+c)]=float(.21*std::sin((position+i)*(131.+79*c)*6.283185307179586/rate)+.07*std::cos((position+i)*1061.*6.283185307179586/rate));
            call(ratios[r],false,(r==5||r==8)&&repeat==0);position+=block;
        }
        bool drained=false;for(int i=0;i<16;++i)if(call(ratios.back(),true,false)==0){drained=true;break;}
        if(mode==BQResampler::RatioOftenChanging){dynamicAllocations+=alloc;dynamicFrees+=frees;}
        const bool passed=finite&&valid&&drained&&(mode!=BQResampler::RatioOftenChanging||(alloc==0&&frees==0));
        failures+=!passed;++cases;
        std::printf("CASE rate=%.0f quality=%d mode=%d transition=%d channels=%d block=%d frames=%d hash=%016llx finite=%d drained=%d alloc=%llu frees=%llu passed=%d\n",rate,int(quality),int(mode),int(transition),channels,block,frames,hash,int(finite),int(drained),alloc,frees,int(passed));
    }
    std::printf("SUMMARY cases=%d failures=%d dynamic_allocations=%llu dynamic_frees=%llu\n",cases,failures,dynamicAllocations,dynamicFrees);
    return failures?1:0;
}
