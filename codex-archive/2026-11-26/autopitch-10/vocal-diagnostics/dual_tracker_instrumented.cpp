// Diagnostic only: actual Extreme engine, unchanged R6/R5 headers, exact two
// registered generalization regressions. No parameter/threshold optimization.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <limits>
#include <vector>
#define private public
#include "sattari_audio_core/SattariLivePitchEngine.h"
#undef private

int main(int argc,char** argv) {
    if(argc!=2)return 2;
    std::ofstream file(argv[1]);if(!file)return 3;
    file<<std::setprecision(17)<<"seed,end_sample,end_seconds,scored,full_hz,full_confidence,full_voiced,full_rms,fast_hz,fast_confidence,fast_voiced,fast_rms,current_selected_hz,current_selected_confidence,current_selected_voiced,published_hz,published_confidence,published_voiced,diag_serial,diag_previousHz,diag_firstBest,diag_firstLag,diag_firstCost,diag_chosenBest,diag_rawHz,diag_rawCost,diag_foldedHz,diag_priorCost,diag_priorStronger,diag_pendingBefore,diag_pendingAfter,diag_released,diag_preMedianHz,diag_finalHz\n";
    constexpr double sr=96000.,hz=311.127,pi=3.14159265358979323846;
    for(unsigned seed:{1940699185u,430445108u}) {
        sattari::dsp::ExtremeLivePitchEngine engine;engine.prepare(sr,128,70,1100);engine.reset();
        const int hop=engine.fastTracker.analysisHopSamples(),window=engine.fastTracker.analysisWindowSamples();
        const int change=(int)std::round(.4*sr),deadline=change+2*window+3*hop,end=deadline+(int)std::round(.35*sr);
        unsigned rng=seed;double phase=0.;bool finite=true;
        std::printf("CONFIG seed=%u full_window=%d full_hop=%d full_onset=%d fast_window=%d fast_hop=%d fast_onset=%d control=%d\n",seed,engine.tracker.analysisWindowSamples(),engine.tracker.analysisHopSamples(),int(engine.tracker.onsetAcceleration),window,hop,int(engine.fastTracker.onsetAcceleration),engine.getControlIntervalSamples());
        for(int n=0;n<end;++n) {
            phase+=2*pi*hz/sr;rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;
            const double noise=(double(rng)/4294967295.-.5)*2.;
            const double tone=n<change?std::sin(phase):.65*std::sin(phase)+.25*std::sin(2*phase)+.1*std::sin(3*phase);
            const float x=(float)(.2*(tone+.60*noise));float y=0;
            engine.process(&x,&y,1,1.0);finite=finite&&std::isfinite(y);
            if(n%hop==0) {
                const auto full=engine.tracker.getResult(),fast=engine.fastTracker.getResult(),current=engine.trackedResult(),published=engine.getPitchResult();
                file<<seed<<','<<n+1<<','<<(n+1)/sr<<','<<(n>=deadline)<<','
                    <<full.frequencyHz<<','<<full.confidence<<','<<full.voiced<<','<<full.rms<<','
                    <<fast.frequencyHz<<','<<fast.confidence<<','<<fast.voiced<<','<<fast.rms<<','
                    <<current.frequencyHz<<','<<current.confidence<<','<<current.voiced<<','
                    <<published.frequencyHz<<','<<published.confidence<<','<<published.voiced<<','<<engine.fastTracker.diagnostic.serial<<','<<engine.fastTracker.diagnostic.previousHz<<','<<engine.fastTracker.diagnostic.firstBest<<','<<engine.fastTracker.diagnostic.firstLag<<','<<engine.fastTracker.diagnostic.firstCost<<','<<engine.fastTracker.diagnostic.chosenBest<<','<<engine.fastTracker.diagnostic.rawHz<<','<<engine.fastTracker.diagnostic.rawCost<<','<<engine.fastTracker.diagnostic.foldedHz<<','<<engine.fastTracker.diagnostic.priorCost<<','<<engine.fastTracker.diagnostic.priorStronger<<','<<engine.fastTracker.diagnostic.pendingBefore<<','<<engine.fastTracker.diagnostic.pendingAfter<<','<<engine.fastTracker.diagnostic.released<<','<<engine.fastTracker.diagnostic.preMedianHz<<','<<engine.fastTracker.diagnostic.finalHz<<'\n';
            }
        }
        std::printf("%s seed=%u frames=%d\n",finite?"PASS":"FAIL",seed,end);
        if(!finite)return 1;
    }
    return 0;
}
