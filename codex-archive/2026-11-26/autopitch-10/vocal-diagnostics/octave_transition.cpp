#include "SattariLivePitchEngine.h"
#include <cstdio>
#include <vector>
#include <cmath>
#include <algorithm>

int main() {
    constexpr double sr=44100.0;
    std::puts("minimum_hz,from_hz,to_hz,gap_ms,window_samples,second_half_median_hz,second_half_voiced_fraction");
    for(double floor:{70.,100.,128.}) for(auto interval:{std::pair{220.,440.},std::pair{440.,220.},std::pair{220.,330.},std::pair{220.,392.}}) for(double gap:{0.,100.}) {
        sattari::dsp::LivePitchTracker tracker;tracker.prepare(sr,floor,1100.,256);
        const int gapSamples=(int)std::round(gap*sr/1000);
        double phase=0.;std::vector<double> hz;int measured=0;
        for(int n=0;n<(int)(2*sr)+gapSamples;++n) {
            double f=n<(int)sr?interval.first:interval.second;
            phase+=2*3.14159265358979323846*f/sr;
            float x=(n>=(int)sr && n<(int)sr+gapSamples)?0.f:(float)(.2*std::sin(phase));
            auto r=tracker.process(&x,1);
            if(n>=(int)(1.5*sr)+gapSamples && n%256==0){++measured;if(r.voiced)hz.push_back(r.frequencyHz);}
        }
        std::sort(hz.begin(),hz.end());
        std::printf("%.0f,%.0f,%.0f,%.0f,%d,%.9f,%.9f\n",floor,interval.first,interval.second,gap,tracker.analysisWindowSamples(),hz.empty()?0:hz[hz.size()/2],(double)hz.size()/measured);
    }
}
