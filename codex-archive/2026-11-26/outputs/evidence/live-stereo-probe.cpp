#include <sattari_audio_core/SattariLivePitchEngine.h>
#include <vector>
#include <cmath>
#include <cstdio>
#include <algorithm>

template<class Engine> void probe(const char* label, int block) {
  Engine l,r; l.prepare(48000,block,70,1100); r.prepare(48000,block,70,1100);
  l.reset(); r.reset();
  sattari::dsp::LiveCorrectionPlanner::Settings s;
  s.amount=1; s.retuneMilliseconds=1.5; s.preserveVibrato=0; s.transitionAmount=1;
  std::vector<float> in(block),a(block),b(block);
  double phase=0, mx=0, err=0, energy=0; long count=0;
  for(int pos=0;pos<48000*3;pos+=block) {
    for(int i=0;i<block;++i){double t=(pos+i)/48000.; double midi=t<1?57.4:(t<2?60.6:64.4);
      phase+=6.283185307179586*440*std::pow(2.,(midi-69)/12)/48000;
      in[i]=.2*std::sin(phase)+.05*std::sin(2*phase);}
    l.processCorrected(in.data(),a.data(),block,s);
    double ratio=std::pow(2.,l.getCorrectionCents()/1200.);
    r.process(in.data(),b.data(),block,ratio);
    for(int i=0;i<block;++i){double d=a[i]-b[i];mx=std::max(mx,std::abs(d));err+=d*d;energy+=a[i]*a[i];++count;}
  }
  std::printf("%s block=%d maxLR=%g diffRMS=%g relativeDiffDb=%g\n",label,block,mx,std::sqrt(err/count),10*std::log10(err/energy));
}
int main(){for(int n:{32,64,128,512}){probe<sattari::dsp::ExtremeLivePitchEngine>("Extreme",n);probe<sattari::dsp::LivePitchEngine>("Range",n);}}
