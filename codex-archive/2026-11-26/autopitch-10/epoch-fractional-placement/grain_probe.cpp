#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#define private public
#include <sattari_audio_core/SattariLivePitchEngine.h>
#undef private
using sattari::dsp::LiveEpochShifter;
constexpr double pi=3.14159265358979323846;
static unsigned long long hashBytes(const std::vector<float>&v){unsigned long long h=1469598103934665603ull;for(float x:v){unsigned char bytes[4];std::memcpy(bytes,&x,4);for(unsigned char b:bytes){h^=b;h*=1099511628211ull;}}return h;}
float value(int i,double sr,int kind){double p=2*pi*173.31*i/sr;uint32_t r=uint32_t(i)*1664525u+1013904223u;double noise=(r>>8)/16777216.-.5;if(kind==0)return .125f;if(kind==1)return float(.15*(std::sin(p)+.4*std::sin(2.13*p)+.3*noise));return i%117==0?.7f:float(.05*noise);}
LiveEpochShifter make(double sr,double period,int kind){LiveEpochShifter e;e.prepare(sr,70,1100,128);e.writePosition=(int)e.inputRing.size()*3/4;e.readPosition=(int)e.inputRing.size()/2-int(period)-16;for(int i=0;i<e.writePosition;++i)e.inputRing[size_t(i&e.mask)]=value(i,sr,kind);return e;}
double rendered(const LiveEpochShifter&e,int64_t i){size_t k=size_t(i&e.mask);return e.normalisationRing[k]>1e-5f?double(e.outputRing[k]/e.normalisationRing[k]):double(e.inputRing[k]);}
int main(){int fails=0,checks=0;double maxdelta=0,minnorm=0,dcerror=0,maxpeak=0;unsigned long negative=0;
 for(double sr:{44100.,48000.,96000.})for(double hz:{73.1,173.3,437.7,1080.1})for(int kind=0;kind<3;++kind)for(double boundary:{0.,.5}){
  double period=sr/hz;auto a=make(sr,period,kind),b=a;int64_t centre=(int64_t)a.inputRing.size()/2;LiveEpochShifter::Epoch epoch{centre,period};a.placeGrain(epoch,centre+boundary-1e-10);b.placeGrain(epoch,centre+boundary+1e-10);double delta=0;
  for(int64_t i=a.readPosition;i<a.writePosition;++i){delta=std::max(delta,std::abs(rendered(a,i)-rendered(b,i)));for(const auto* e:{&a,&b}){const auto ix=size_t(i&e->mask);minnorm=std::min(minnorm,double(e->normalisationRing[ix]));negative+=e->normalisationRing[ix]<0;double y=rendered(*e,i);maxpeak=std::max(maxpeak,std::abs(y));if(kind==0)dcerror=std::max(dcerror,std::abs(y-.125));}}
  maxdelta=std::max(maxdelta,delta);++checks;bool ok=delta<=1e-6;fails+=!ok;std::printf("BOUNDARY %.0f %.1f %d %.1f delta=%.12g %s\n",sr,hz,kind,boundary,delta,ok?"PASS":"FAIL");
 }
 for(double sr:{44100.,48000.,96000.})for(double hz:{73.1,437.7,1080.1}){auto e=make(sr,sr/hz,1);int64_t c=e.inputRing.size()/2;e.placeGrain({c,sr/hz},double(c));std::printf("INTEGER %.0f %.1f output=%llu weight=%llu\n",sr,hz,hashBytes(e.outputRing),hashBytes(e.normalisationRing));}
 for(double sr:{44100.,48000.,96000.})for(double frequency:{1000.,4000.,8000.,12000.,16000.,20000.}){
  const double period=sr/73.1;auto e=make(sr,period,0);int64_t centre=e.inputRing.size()/2;for(int i=0;i<e.writePosition;++i)e.inputRing[size_t(i&e.mask)]=float(.2*std::sin(2*pi*frequency*i/sr));e.placeGrain({centre,period},centre+.5);
  double ss=0,cc=0,sc=0,sy=0,cy=0;for(int k=-int(period/4);k<=int(period/4);++k){double p=2*pi*frequency*(centre+k-.5)/sr,s=std::sin(p),c=std::cos(p),y=rendered(e,centre+k);ss+=s*s;cc+=c*c;sc+=s*c;sy+=s*y;cy+=c*y;}
  double determinant=ss*cc-sc*sc,as=(sy*cc-cy*sc)/determinant,ac=(cy*ss-sy*sc)/determinant;std::printf("RESPONSE %.0f %.0f gain_db=%.9g\n",sr,frequency,20*std::log10(std::sqrt(as*as+ac*ac)/.2));
 }
 std::printf("SUMMARY checks=%d failures=%d maximum_boundary_delta=%.12g minimum_weight=%.12g negative_weight_bins=%lu dc_error=%.12g peak=%.12g\n",checks,fails,maxdelta,minnorm,negative,dcerror,maxpeak);return 0;
}
