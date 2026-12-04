#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>
#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>
#endif
#define private public
#include "sattari_audio_core/SattariLivePitchEngine.h"
#undef private

using Tracker = sattari::dsp::LivePitchTracker;
static unsigned allocations = 0;
static bool audit = false;
void* operator new(std::size_t n) { if(audit)++allocations; if(void* p=std::malloc(n?n:1))return p; throw std::bad_alloc(); }
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p,std::size_t) noexcept { std::free(p); }
void operator delete[](void* p,std::size_t) noexcept { std::free(p); }

namespace {
constexpr double pi=3.14159265358979323846;
int checks=0,failures=0;
uint64_t hash=1469598103934665603ull;
template<class T> void add(const T& x) { const auto* p=reinterpret_cast<const unsigned char*>(&x);for(size_t i=0;i<sizeof(x);++i){hash^=p[i];hash*=1099511628211ull;} }
void check(bool ok,const char* what) { ++checks;if(!ok){++failures;std::printf("FAIL %s\n",what);} }
bool same(float a,float b) { uint32_t x,y;std::memcpy(&x,&a,4);std::memcpy(&y,&b,4);return x==y; }
float noise(unsigned& x) { x^=x<<13;x^=x>>17;x^=x<<5;return float((double(x)/4294967295.-.5)*2); }

// The exact frozen scalar arithmetic, not a higher-precision approximation.
__attribute__((noinline)) float scalar(const float* a,const float* b,int count) {
    float difference=0.0f;
    for(int i=0;i<count;++i){const float d=a[i]-b[i];difference+=d*d;}
    return difference;
}

void kernels(bool exact=true) {
    Tracker tracker;tracker.prepare(48000,70,1100,256);
    const std::array<int,18> lags {2,3,4,5,6,7,8,9,21,22,23,24,173,188,221,240,315,343};
    const std::array<int,26> counts {0,1,2,3,4,5,7,8,15,16,17,31,32,33,63,64,65,127,128,129,271,290,323,338,680,708};
    unsigned rng=0x72ab9163u;
    long rawComparisons=0,cmndComparisons=0;
    for(int shape=0;shape<7;++shape)for(int lag:lags)for(int count:counts) {
        const int length=count+lag+1,offset=(lag+count)%4;
        std::vector<float> input(size_t(length+offset+4));float* frame=input.data()+offset;
        for(int i=0;i<length;++i) {
            const float n=noise(rng);
            frame[i]=shape==0?0.f:shape==1?std::copysign(0.f,n):shape==2?n:
                shape==3?n*1e-10f:shape==4?n*1e-22f:shape==5?n*1e8f:
                float(.2*std::sin(i*.123)+.13*std::sin(i*.246));
        }
        // This final sample is intentionally excluded by the existing -1 in
        // comparison length. A vector overread must not feed it into any lane.
        frame[length-1]=std::numeric_limits<float>::quiet_NaN();
        std::vector<float> expected(size_t(lag+1),1.f);
        double running=0;
        for(int tau=1;tau<=lag;++tau) {
            const float d=scalar(frame,frame+tau,count);running+=double(d);
            expected[size_t(tau)]=float(running>1e-18?double(d)*double(tau)/running:1.);
        }
        tracker.minLag=2;
        tracker.yin.assign(size_t(lag+2),std::numeric_limits<float>::quiet_NaN());
        const int best=tracker.yinSearch(frame,length,lag,(count%2)!=0);
        add(best);
        bool equal=true;
        for(int tau=0;tau<=lag;++tau){equal&=same(tracker.yin[size_t(tau)],expected[size_t(tau)]);add(tracker.yin[size_t(tau)]);++cmndComparisons;}
        if(exact)check(equal,"full CMND equals exact scalar oracle");
        check(std::isnan(tracker.yin[size_t(lag+1)]),"CMND leaves unused output sentinel unchanged");
#if defined(CANDIDATE_LANES)
        if constexpr (Tracker::useAdjacentLagDifferences) for(int tau=1;tau+3<=lag;tau+=4) {
            const auto got=Tracker::fourLagDifferences(frame,frame+tau,count);
            bool equalRaw=true;
            for(int lane=0;lane<4;++lane){equalRaw&=same(got[size_t(lane)],scalar(frame,frame+tau+lane,count));++rawComparisons;}
            if(exact)check(equalRaw,"four raw lag sums equal original scalar order");
        }
#endif
    }
    // A short onset search must not consume CMND values left by an earlier
    // longer frame. Poison every unused lag on each low/high/low transition.
    std::array<float,1024> changing{};
    for(auto& x:changing)x=noise(rng)*.2f;
    tracker.yin.resize(345);
    for(int lag:{21,343,22,240,23,315,24,343,21}) {
        std::fill(tracker.yin.begin(),tracker.yin.end(),std::numeric_limits<float>::quiet_NaN());
        const int count=1024-lag-1;
        tracker.minLag=2;add(tracker.yinSearch(changing.data(),1024,lag,true));
        double running=0;bool equal=true;
        for(int tau=1;tau<=lag;++tau){const float d=scalar(changing.data(),changing.data()+tau,count);running+=double(d);const float expected=float(running>1e-18?double(d)*tau/running:1.);equal&=same(tracker.yin[size_t(tau)],expected);add(tracker.yin[size_t(tau)]);}
        if(exact)check(equal,"changing lag limit exactly matches scalar CMND");
        check(std::all_of(tracker.yin.begin()+lag+1,tracker.yin.end(),[](float x){return std::isnan(x);}),"changing lag limit preserves poisoned unused state");
    }
    // Independent values immediately around the CMND tiny-energy branch.
    bool energyBelow=false,energyAbove=false;
    for(float amplitude:{std::nextafter(1e-9f,0.f),1e-9f,std::nextafter(1e-9f,1.f)}) {
        std::array<float,7> frame{0,amplitude,0,-amplitude,0,amplitude,0};
        const double firstDifference=scalar(frame.data(),frame.data()+1,1);energyBelow|=firstDifference<=1e-18;energyAbove|=firstDifference>1e-18;
        tracker.yin.assign(6,1.f);tracker.minLag=2;add(tracker.yinSearch(frame.data(),6,4,false));
        double running=0;bool equal=true;
        for(int tau=1;tau<=4;++tau){const float d=scalar(frame.data(),frame.data()+tau,1);running+=double(d);const float expected=float(running>1e-18?double(d)*tau/running:1.);equal&=same(tracker.yin[size_t(tau)],expected);add(tracker.yin[size_t(tau)]);}
        if(exact)check(equal,"near tiny-energy normalization threshold remains exact");
    }
#if defined(CANDIDATE_LANES)
    const auto empty=Tracker::fourLagDifferences(nullptr,nullptr,0);
    check(std::all_of(empty.begin(),empty.end(),[](float x){return same(x,0.f);}),"zero count accepts null input without reads");
#endif
    check(energyBelow&&energyAbove,"energy fixtures straddle the actual tiny-energy branch");
    // Place the last actually read sample against a protected page. This
    // includes every lag remainder and short counts; compiler loads cannot
    // cross the retained source extent even if an unused lane is later masked.
#if defined(__unix__) || defined(__APPLE__)
    const size_t page=size_t(sysconf(_SC_PAGESIZE));
    void* memory=mmap(nullptr,page*2,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
    check(memory!=MAP_FAILED,"guard mapping available");
    if(memory!=MAP_FAILED) {
        check(mprotect(static_cast<char*>(memory)+page,page,PROT_NONE)==0,"guard page protected");
        for(int lag:{2,3,4,5,6,7,8,9,343})for(int count:{1,2,3,4,5,271,680}) {
            const int used=count+lag;float* frame=reinterpret_cast<float*>(static_cast<char*>(memory)+page)-used;
            for(int i=0;i<used;++i)frame[i]=noise(rng)*.2f;
            tracker.yin.assign(size_t(lag+2),1.f);tracker.minLag=2;
            const int best=tracker.yinSearch(frame,used+1,lag,true);add(best);
            check(std::isfinite(tracker.yin[size_t(lag)]),"guard-edge CMND finite without overread");
        }
        munmap(memory,page*2);
    }
#endif
    std::printf("KERNEL raw_comparisons=%ld cmnd_comparisons=%ld fingerprint=%016llx\n",rawComparisons,cmndComparisons,(unsigned long long)hash);
}

void resultHash(const Tracker::Result& r) { add(r.frequencyHz);add(r.periodSamples);add(r.confidence);add(r.rms);add(r.voiced); }
void stateHash(const Tracker& t) {
    resultHash(t.getResult());add(t.write);add(t.filled);add(t.samplesToAnalysis);add(t.decimationPhase);add(t.decimationAccumulator);
    add(t.candidateCount);add(t.dropoutCount);add(t.medianCount);add(t.medianWrite);add(t.pendingRawHz);add(t.pendingRawSamples);
    for(float x:t.ring)add(x);for(float x:t.linear)add(x);for(float x:t.yin)add(x);for(double x:t.recentHz)add(x);
}

void histories() {
    for(double rate:{44100.,48000.,96000.})for(int profile=0;profile<3;++profile) {
        const double floor=profile==0?70.:profile==1?128.:100.;const int hop=profile==2?128:256;
        Tracker t;t.prepare(rate,floor,1100,hop);t.setOnsetAcceleration(profile==2);
        std::vector<float> source(size_t(rate*1.4));unsigned rng=0x19426511u;double phase=0;
        for(size_t n=0;n<source.size();++n) {
            const double time=n/rate;double hz=time<.3?220.:time<.6?440.:time<.9?311.127:180.*std::pow(2.,std::min(1.,(time-.9)/.4));
            phase+=2*pi*hz/rate;source[n]=time<.04|| (time>.75&&time<.8)?0.f:float(.2*(.65*std::sin(phase)+.25*std::sin(2*phase)+.1*std::sin(3*phase)+.60*noise(rng)));
        }
        uint64_t input=hash;hash=1469598103934665603ull;for(float x:source)add(x);const uint64_t sourceHash=hash;hash=input;
        const auto before=allocations;audit=true;
        for(size_t pos=0;pos<source.size();) {
            const int n=std::min(int(source.size()-pos),std::array<int,7>{1,17,64,128,3,257,31}[pos%7]);
            t.process(source.data()+pos,n);stateHash(t);pos+=size_t(n);
            if(pos>=size_t(rate*.7)&&pos-size_t(n)<size_t(rate*.7))t.reset();
        }
        audit=false;check(allocations==before,"fragmented tracker history and reset allocate no C++ objects");
        std::printf("HISTORY rate=%.0f profile=%d input=%016llx fingerprint=%016llx\n",rate,profile,(unsigned long long)sourceHash,(unsigned long long)hash);
    }
}

void engines() {
    for(double rate:{44100.,48000.,96000.})for(int kind=0;kind<2;++kind) {
        sattari::dsp::ExtremeLivePitchEngine extreme[2];sattari::dsp::LivePitchEngine range[2];
        for(auto& e:extreme){e.prepare(rate,128,70,1100);e.reset();}
        for(auto& e:range){e.prepare(rate,128,70,1100);e.reset();}
        sattari::dsp::LiveCorrectionPlanner::Settings settings;settings.amount=1;settings.retuneMilliseconds=3;
        std::array<float,32> l{},r{},a{},b{};double phase=0;unsigned rng=0x4921461u;
        const auto before=allocations;audit=true;
        for(int pos=0;pos<int(rate*.9);) {
            const int maxCount=kind==0?extreme[0].getSamplesUntilControlUpdate():32;
            const int count=std::min({32,maxCount,int(rate*.9)-pos});
            for(int i=0;i<count;++i){phase+=2*pi*((pos+i)<rate*.4?220.:440.)/rate;l[size_t(i)]=float(.2*std::sin(phase)+.04*noise(rng));r[size_t(i)]=float(-.7*l[size_t(i)]+.01*std::sin(phase*.79));}
            bool followed;
            if(kind==0){extreme[0].processCorrected(l.data(),a.data(),count,settings);followed=extreme[1].processFollowing(r.data(),b.data(),count,extreme[0]);resultHash(extreme[0].getPitchResult());resultHash(extreme[1].getPitchResult());}
            else {range[0].processCorrected(l.data(),a.data(),count,settings);followed=range[1].processFollowing(r.data(),b.data(),count,range[0]);resultHash(range[0].getPitchResult());resultHash(range[1].getPitchResult());}
            if(!followed)++failures;
            for(int i=0;i<count;++i){add(a[size_t(i)]);add(b[size_t(i)]);if(!std::isfinite(a[size_t(i)])||!std::isfinite(b[size_t(i)]))++failures;}
            pos+=count;
        }
        audit=false;check(allocations==before,"linked actual engine processing makes no C++ new calls");
        std::printf("ENGINE rate=%.0f kind=%d fingerprint=%016llx\n",rate,kind,(unsigned long long)hash);
    }
}

__attribute__((noinline)) int actualSearch(Tracker& t,const float* input,int length,int lag) {
    return t.yinSearch(input,length,lag,true);
}

void benchmark() {
    Tracker t;t.prepare(48000,70,1100,256);
    std::array<std::array<float,1024>,16> inputs{};unsigned rng=0x7162923u;
    for(auto& input:inputs)for(size_t i=0;i<input.size();++i)input[i]=float(.2*std::sin(i*.073)+.07*noise(rng));
    for(auto config:std::array<std::array<int,2>,3>{{{1024,343},{512,240},{512,188}}}) {
        const int length=config[0],lag=config[1];t.yin.assign(size_t(lag+2),1.f);t.minLag=21;
        for(int i=0;i<100;++i)add(actualSearch(t,inputs[size_t(i%16)].data(),length,lag));
        std::array<double,3000> micros{};
        for(size_t i=0;i<micros.size();++i){const auto start=std::chrono::steady_clock::now();const int selected=actualSearch(t,inputs[i%16].data(),length,lag);const auto end=std::chrono::steady_clock::now();micros[i]=std::chrono::duration<double,std::micro>(end-start).count();add(selected);add(t.yin[size_t(lag)]);}
        double sum=0;for(double x:micros)sum+=x;std::sort(micros.begin(),micros.end());
        std::printf("BENCH length=%d lag=%d mean_us=%.9f median_us=%.9f p99_us=%.9f max_us=%.9f fingerprint=%016llx\n",length,lag,sum/micros.size(),micros[micros.size()/2],micros[size_t(micros.size()*.99)],micros.back(),(unsigned long long)hash);
    }
}
}

int main(int argc,char** argv) {
    audit=true;const auto empty=allocations;audit=false;
    check(allocations==empty,"empty allocation audit remains zero");
    void* (*volatile allocate)(std::size_t)=::operator new;
    audit=true;void* control=allocate(17);audit=false;::operator delete(control);
    check(allocations==empty+1,"allocation audit detects a deliberate C++ new call");
    if(argc>1&&std::strcmp(argv[1],"history")==0){histories();engines();}
    else if(argc>1&&std::strcmp(argv[1],"bench")==0)benchmark();
    else if(argc>1&&std::strcmp(argv[1],"memory")==0){
        std::puts("MEMORY MODE: exact Release arithmetic assertions excluded because sanitizer instrumentation changes scalar oracle contraction; bounds, finiteness, allocation and actual state/engine processing remain exercised.");
        kernels(false);histories();engines();
    }
    else {kernels();hash=1469598103934665603ull;histories();engines();}
    std::printf("SUMMARY checks=%d failures=%d allocations=%u\n",checks,failures,allocations);
    return failures?1:0;
}
