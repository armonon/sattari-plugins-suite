#include "sattari_audio_core/SattariCrepePitch.h"
#include <atomic>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <thread>

static std::atomic<bool> audit {false};
static std::atomic<unsigned> allocationCount {0};
void* operator new (std::size_t n) { if (audit.load()) ++allocationCount; if (auto* p = std::malloc(n)) return p; throw std::bad_alloc(); }
void operator delete (void* p) noexcept { std::free(p); }
void* operator new[] (std::size_t n) { return ::operator new(n); }
void operator delete[] (void* p) noexcept { ::operator delete(p); }
using namespace sattari::dsp;
int checks = 0, failures = 0;
void check(bool ok,const char* text) { ++checks; failures += !ok; std::printf("%s %s\n",ok?"PASS":"FAIL",text); }
struct Payload { std::uint64_t sequence=0; std::array<std::uint64_t,256> samples{}; };

int main(int argc,char** argv) {
    {
        CrepeLatestSnapshot<Payload> slot;
        Payload p;
        check(!slot.consumeLatest(p),"fresh mailbox is empty");
        for (std::uint64_t i=1;i<=7;++i) { auto& s=slot.beginWrite(); s.sequence=i; s.samples.fill(i*7); slot.publishWritten(); }
        check(slot.consumeLatest(p) && p.sequence==7 && p.samples.back()==49,"latest overwrites only unconsumed intermediate values");
        check(!slot.consumeLatest(p),"no duplicate consumption without publication");
        std::atomic<bool> done{false}; std::atomic<unsigned> errors{0},reads{0};
        std::thread writer([&] {
            for (std::uint64_t i=8;i<=200000;++i) { auto& s=slot.beginWrite(); s.sequence=i; s.samples.fill(i*7); slot.publishWritten(); if ((i&255)==0)std::this_thread::yield(); }
            done.store(true,std::memory_order_release);
        });
        std::thread reader([&] {
            std::uint64_t previous=7;
            while(!done.load(std::memory_order_acquire)) {
                if(const auto* s=slot.readLatest()) {
                    const auto seq=s->sequence;
                    if(seq<=previous) ++errors;
                    // Deliberate consumer delay while it retains ownership.
                    if ((seq&63)==0)std::this_thread::yield();
                    for(auto sample:s->samples) if(sample!=seq*7)++errors;
                    previous=seq;++reads;
                }
            }
            if(const auto* s=slot.readLatest()) { if(s->sequence<previous)++errors;for(auto sample:s->samples)if(sample!=s->sequence*7)++errors; }
        });
        writer.join(); reader.join();
        std::printf("METRIC snapshot_reads=%u incoherent_values=%u\n",reads.load(),errors.load());
        check(reads>0 && errors==0,"concurrent immutable frame ownership remains coherent");
    }
    {
        CrepePitchResultMailbox mailbox;
        CrepePitch r; r.inferred=true;r.voiced=true;r.frequencyHz=440;r.confidence=.9f;r.epoch=9;r.sampleEnd=48000;r.frameSequence=1;
        mailbox.publish(r); CrepePitch output;
        check(mailbox.consumeLatest(output) && output.frequencyHz==440 && output.sampleEnd==48000 && output.epoch==9,"coherent frequency confidence and source timestamp");
        check(isFreshCrepePitch(output,9,48010,100),"fresh matching epoch accepted");
        check(!isFreshCrepePitch(output,10,48010,100),"old prepare/reset epoch rejected");
        check(!isFreshCrepePitch(output,9,48200,100),"stale result rejected");
        check(!isFreshCrepePitch(output,9,47999,100),"future result rejected");
        output.inferred=false;check(!isFreshCrepePitch(output,9,48010,100),"unexecuted inference rejected");
    }
    {
        CrepePitchTracker tracker;tracker.prepare(96000);
        std::array<float,128> block{};
        const auto epoch=tracker.currentInputEpoch();
        audit.store(true);
        for(int i=0;i<1000;++i)tracker.pushBlock(block.data(),int(block.size()));
        tracker.reset();
        audit.store(false);
        check(allocationCount==0,"prepared snapshot push and reset allocate no C++ storage");
        check(tracker.currentInputSample()==0 && tracker.currentInputEpoch()==epoch+1,"reset begins a new input epoch");
    }
#if SATTARI_HAS_ONNX
    if(argc!=2) { std::fprintf(stderr,"model argument required\n");return 2; }
    for(double rate:{44100.,48000.,96000.}) {
        CrepePitchTracker tracker;tracker.prepare(rate);check(tracker.loadModel(argv[1]),"pinned real model loads");
        check(!tracker.analyse().inferred,"no inference before input snapshot exists");
        std::array<float,128> block{};double phase=0;
        CrepePitch latest;
        for(int note:{57,69,76}) {
            const double hz=440.*std::pow(2.,(note-69)/12.);
            for(int chunk=0;chunk<int(rate*.3/128);++chunk) {
                for(auto& v:block) { v=float(.14*(std::sin(phase)+.18*std::sin(2*phase)));phase+=6.283185307179586*hz/rate; }
                tracker.pushBlock(block.data(),int(block.size()));
                if(chunk%8==7 && chunk+1<int(rate*.3/128))latest=tracker.analyse();
            }
            latest=tracker.analyse();
            const double cents=latest.frequencyHz>0?1200.*std::log2(latest.frequencyHz/hz):10000.;
            std::printf("METRIC rate=%.0f note=%d hz=%.5f confidence=%.6f cents=%.5f sequence=%llu input_sample=%llu\n",rate,note,latest.frequencyHz,latest.confidence,cents,(unsigned long long)latest.frameSequence,(unsigned long long)latest.sampleEnd);
            check(latest.inferred && latest.voiced && std::abs(cents)<35,"actual model returns voiced pitch for independent harmonic fixture");
            check(latest.sampleEnd==tracker.currentInputSample() && latest.epoch==tracker.currentInputEpoch(),"inference timestamp identifies consumed newest input");
            check(!tracker.analyse().inferred,"same input does not manufacture repeated inference generations");
        }
        const auto oldEpoch=latest.epoch;tracker.reset();
        check(!isFreshCrepePitch(latest,tracker.currentInputEpoch(),tracker.currentInputSample(),100000),"reset invalidates previously successful inference");
        tracker.pushBlock(block.data(),int(block.size()));
        latest=tracker.analyse();
        check(latest.inferred && latest.epoch==oldEpoch+1 && latest.sampleEnd==128,"post-reset inference carries new epoch and sample time");
    }
    {
        CrepePitchTracker tracker; tracker.prepare(48000);
        check(tracker.loadModel(argv[1]),"concurrent tracker real model loads");
        CrepePitchResultMailbox results;
        std::atomic<bool> finished{false};
        std::atomic<unsigned> inferred{0};
        std::thread worker([&] {
            while(!finished.load(std::memory_order_acquire)) {
                auto result=tracker.analyse();
                if(result.inferred) { results.publish(result);++inferred; }
                else std::this_thread::yield();
            }
        });
        unsigned consumed=0,coherenceErrors=0,freshNewEpoch=0,oldEpochRejected=0;
        const auto originalEpoch=tracker.currentInputEpoch();
        std::array<float,128> block{};double phase=0;CrepePitch retained;
        for(int i=0;i<4000;++i) {
            if(i==2000)tracker.reset();
            const auto targetHz=i<2000?220.:440.;
            for(auto& sample:block) { sample=float(.2*std::sin(phase));phase+=6.283185307179586*targetHz/48000.; }
            tracker.pushBlock(block.data(),128);
            CrepePitch current;
            if(results.consumeLatest(current)) {
                ++consumed;
                if(!current.inferred || current.sampleEnd%128 || !std::isfinite(current.frequencyHz) || !std::isfinite(current.confidence))++coherenceErrors;
                retained=current;
            }
            if(isFreshCrepePitch(retained,tracker.currentInputEpoch(),tracker.currentInputSample(),4800)) {
                if(retained.epoch>originalEpoch)++freshNewEpoch;
            } else if(retained.inferred && retained.epoch==originalEpoch && i>=2000) ++oldEpochRejected;
            // Deliberately overrun input faster than realtime, while allowing
            // multiple actual inferences to finish before and after reset.
            if((i&7)==0)std::this_thread::sleep_for(std::chrono::microseconds(150));
        }
        // The deliberately accelerated producer can make all intermediate
        // results stale. Give the worker a bounded chance to consume its final
        // snapshot while the input clock is held still, never weaken freshness.
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(1);
        while(!freshNewEpoch && std::chrono::steady_clock::now()<deadline) {
            CrepePitch current;
            if(results.consumeLatest(current)) {
                ++consumed;
                if(isFreshCrepePitch(current,tracker.currentInputEpoch(),tracker.currentInputSample(),4800)
                   && current.epoch>originalEpoch) ++freshNewEpoch;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        finished.store(true,std::memory_order_release);worker.join();
        std::printf("METRIC concurrent_inferences=%u consumed=%u incoherent=%u accepted_new_epoch=%u rejected_old_epoch=%u\n",inferred.load(),consumed,coherenceErrors,freshNewEpoch,oldEpochRejected);
        check(inferred>4 && consumed>4 && coherenceErrors==0,"real concurrent inference publishes coherent consumed generations");
        check(freshNewEpoch>0,"concurrent reset recovers fresh results in the new epoch");
    }
#else
    (void)argc;(void)argv;
#endif
    std::printf("SUMMARY checks=%d failures=%d\n",checks,failures);return failures?1:0;
}
