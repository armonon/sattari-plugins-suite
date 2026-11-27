#include <sattari_audio_core/SattariLivePitchEngine.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <type_traits>

template<typename Engine>
bool run(double sr)
{
    Engine lead, follower;
    lead.prepare(sr, 128, 100.0, 1100.0); follower.prepare(sr, 128, 100.0, 1100.0);
    sattari::dsp::LiveCorrectionPlanner::Settings settings;
    settings.forcedTargetMidi=72; settings.retuneMilliseconds=3.0;
    sattari::dsp::LivePitchTracker::Result guide;
    guide.frequencyHz=445.0; guide.periodSamples=sr/445.0; guide.confidence=.98f; guide.rms=.1f; guide.voiced=true;
    std::array<float,128> a{},b{};
    double maxDiff=0.0, peak=0.0;
    for(int pos=0;pos<8192;)
    {
        int count=128;
        if constexpr(std::is_same_v<Engine,sattari::dsp::ExtremeLivePitchEngine>)count=lead.getSamplesUntilControlUpdate();
        count=std::min(count,8192-pos);
        for(int i=0;i<count;++i)a[(size_t)i]=b[(size_t)i]=(float)(.18*std::sin(6.283185307179586*445*(pos+i)/sr));
        lead.processCorrected(a.data(),a.data(),count,settings,&guide);
        follower.process(b.data(),b.data(),count,std::pow(2.0,lead.getCorrectionCents()/1200.0),&guide);
        for(int i=0;i<count;++i){maxDiff=std::max(maxDiff,std::abs((double)a[(size_t)i]-b[(size_t)i]));peak=std::max(peak,std::abs((double)a[(size_t)i]));}
        pos+=count;
    }
    bool ok=maxDiff==0.0&&peak>.01;
    std::printf("%s guided %s %.0f maxLR=%g peak=%g\n",ok?"PASS":"FAIL",std::is_same_v<Engine,sattari::dsp::ExtremeLivePitchEngine>?"Extreme":"Live",sr,maxDiff,peak);
    return ok;
}
int main(){bool ok=true;for(double sr:{44100.,48000.,96000.}){ok&=run<sattari::dsp::ExtremeLivePitchEngine>(sr);ok&=run<sattari::dsp::LivePitchEngine>(sr);}return ok?0:1;}
