#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>
#include <cstdio>
#define private public
#include <sattari_audio_core/SattariLivePitchEngine.h>
#undef private
using sattari::dsp::LiveEpochShifter;
int main(){double maximum=0;
 for(double period:{44.44,73.7,277.13,685.7})for(double fraction:{.01,.1,.25,.5,.75,.9,.99}){
  LiveEpochShifter zero;zero.prepare(48000,70,1100,128);zero.writePosition=6000;zero.readPosition=0;const int centre=3000,half=int(period);LiveEpochShifter::Epoch epoch{centre,period};const double synthesis=centre+fraction;
  auto reference=zero;reference.placeGrain(epoch,synthesis);std::vector<double> l1(zero.outputRing.size(),0);auto impulse=zero;
  for(int k=-half;k<=half;++k){std::fill(impulse.inputRing.begin(),impulse.inputRing.end(),0);std::fill(impulse.outputRing.begin(),impulse.outputRing.end(),0);std::fill(impulse.normalisationRing.begin(),impulse.normalisationRing.end(),0);impulse.inputRing[size_t(centre+k)]=1;impulse.placeGrain(epoch,synthesis);for(size_t i=0;i<l1.size();++i)l1[i]+=std::abs(double(impulse.outputRing[i]));}
  double gain=0;int where=0;for(size_t i=0;i<l1.size();++i)if(reference.normalisationRing[i]>1e-5f){double g=l1[i]/reference.normalisationRing[i];if(g>gain){gain=g;where=int(i);}}
  auto adversarial=zero;
  for(int k=-half;k<=half;++k){std::fill(impulse.inputRing.begin(),impulse.inputRing.end(),0);std::fill(impulse.outputRing.begin(),impulse.outputRing.end(),0);std::fill(impulse.normalisationRing.begin(),impulse.normalisationRing.end(),0);impulse.inputRing[size_t(centre+k)]=1;impulse.placeGrain(epoch,synthesis);adversarial.inputRing[size_t(centre+k)]=impulse.outputRing[size_t(where)]>=0?.1f:-.1f;}
  adversarial.placeGrain(epoch,synthesis);double actual=adversarial.outputRing[size_t(where)]/adversarial.normalisationRing[size_t(where)];maximum=std::max(maximum,gain);std::printf("EDGE period=%.2f fraction=%.2f gain=%.9g destination=%d weight=%.9g input_peak=.1 actual_output=%.9g\n",period,fraction,gain,where,reference.normalisationRing[size_t(where)],actual);std::fflush(stdout);
 }
 std::printf("MAXIMUM_GAIN %.12g\n",maximum);
}
