#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <new>
static bool counting=false;static unsigned allocations=0;
void* operator new(std::size_t n){if(counting)++allocations;if(void*p=std::malloc(n))return p;throw std::bad_alloc();}
void* operator new[](std::size_t n){return ::operator new(n);}
void operator delete(void*p)noexcept{std::free(p);}void operator delete[](void*p)noexcept{std::free(p);}
#define private public
#include <sattari_audio_core/SattariLivePitchEngine.h>
#undef private
using namespace sattari::dsp;
constexpr double pi=3.14159265358979323846;
static int checks=0,failures=0;static double maxPhaseDifference=0;static unsigned long activeTaps=0,futureTaps=0,expiredTaps=0;
void check(bool ok,const char*label){++checks;if(!ok)++failures;std::printf("%s %s\n",ok?"PASS":"FAIL",label);}
float signal(int i,double sr,double hz,int kind){
 const double t=i/sr,p=2*pi*hz*t;
 uint32_t bits=uint32_t(i)*747796405u+2891336453u;bits=((bits>>((bits>>28u)+4u))^bits)*277803737u;bits=(bits>>22u)^bits;
 const double noise=double(bits)/4294967295.-.5;
 if(kind==0)return float(.2*std::sin(p));
 if(kind==1)return float(.13*(std::sin(p)+.6*std::sin(2*p+.3)+.3*std::sin(3*p-.2)));
 if(kind==2)return float(.14*(std::sin(p)+.7*noise));
 return float(.12*((.7+.3*std::sin(2*pi*17.31*t))*std::sin(p+.4*std::sin(2*pi*3.71*t))+.55*std::sin(2.013*p)+.5*noise)+(i%977==0?.1:0));
}
void audit(const ExtremePitchShifter&e){
 if(!e.validPeriod||!e.hasCycle||e.writePosition<e.sr*.12)return;
 const double phase=e.phase-e.smoothedRatio/e.smoothedPeriod;
 const double x=std::clamp(phase*5.,0.,1.),blend=x*x*(3.-2*x);
 const double offset=phase*e.smoothedPeriod;
 auto taps=[&](double pos){++activeTaps;const auto i=(int64_t)std::floor(pos);futureTaps+=i+2>=e.writePosition-1;expiredTaps+=i-1<e.writePosition-1-(int64_t)e.ring.size();};
 if(blend>0)taps(double(e.currentCycleStart)+offset);
 if(blend<1){
#ifdef CANDIDATE
 taps(double(e.previousCycleStart)+e.previousCycleOffset+offset);
#else
 taps(double(e.previousCycleStart)+offset);
#endif
 }
}
int main(){
 for(double sr:{44100.,48000.,96000.})for(double hz:{73.1,173.3,437.7,1080.1})for(double ratio:{.5,.78,1.31,2.})for(int kind=0;kind<4;++kind){
  ExtremePitchShifter e;e.prepare(sr,128);e.setWideCycleAlignment(true);e.setControl(ratio,true,sr/hz,1,true);
  const int warm=4096+int(4*sr/hz);float out=0;
  for(int i=0;i<warm;++i){float in=signal(i,sr,hz,kind);e.render(&in,&out,1);}
  auto below=e,above=e;below.phase=1.-1e-10;above.phase=1.+1e-10;float in=signal(warm,sr,hz,kind),a=0,b=0;
  counting=true;below.render(&in,&a,1);above.render(&in,&b,1);counting=false;
  const double delta=std::abs(double(a)-b);maxPhaseDifference=std::max(maxPhaseDifference,delta);
  char label[200];std::snprintf(label,sizeof(label),"phase continuity sr=%.0f hz=%.1f ratio=%.2f signal=%d difference=%.9g",sr,hz,ratio,kind,delta);check(std::isfinite(a)&&std::isfinite(b)&&delta<=1e-6,label);
 }
 for(double sr:{44100.,48000.,96000.})for(int kind=0;kind<4;++kind){
  ExtremePitchShifter e;e.prepare(sr,128);e.setWideCycleAlignment(true);const auto oldFuture=futureTaps,oldExpired=expiredTaps;
  for(int i=0;i<int(.7*sr);++i){const int segment=int(i/(.023*sr));const double hz=std::array<double,6>{73.1,1080.1,173.3,437.7,91.7,877.3}[segment%6];const double ratio=std::array<double,4>{.5,2.,.78,1.31}[segment%4];
   if(i%32==0)e.setControl(ratio,true,sr/hz,.2584,true);
   float in=signal(i,sr,hz,kind),out=0;counting=true;e.render(&in,&out,1);counting=false;audit(e);
  }
  char label[160];std::snprintf(label,sizeof(label),"active causal taps sr=%.0f signal=%d future=%lu expired=%lu",sr,kind,futureTaps-oldFuture,expiredTaps-oldExpired);check(futureTaps==oldFuture&&expiredTaps==oldExpired,label);
  counting=true;e.reset();counting=false;ExtremePitchShifter fresh;fresh.prepare(sr,128);fresh.setWideCycleAlignment(true);e.setControl(1.31,true,sr/173.3,1,true);fresh.setControl(1.31,true,sr/173.3,1,true);bool exact=true;
  for(int i=0;i<2048;++i){float in=signal(i,sr,173.3,kind),a=0,b=0;e.render(&in,&a,1);fresh.render(&in,&b,1);exact&=a==b;}check(exact,"reset equals fresh output");
 }
 check(allocations==0,"audited render/reset allocation-free");
 std::printf("SUMMARY checks=%d failures=%d max_phase_difference=%.12g active_taps=%lu future_taps=%lu expired_taps=%lu allocations=%u\n",checks,failures,maxPhaseDifference,activeTaps,futureTaps,expiredTaps,allocations);return failures?1:0;
}
