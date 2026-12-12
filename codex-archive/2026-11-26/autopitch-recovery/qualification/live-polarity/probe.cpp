#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>
#include <cstdio>
#include <tuple>
#define private public
#include "InstrumentedLive.h"
#undef private
struct Grain {long long analysis,synthesis;double period,position;};
std::vector<Grain> ga,gb; const void* lead;
void recordGrain(const void* self,long long a,long long s,double p,double x){(self==lead?ga:gb).push_back({a,s,p,x});}
int main(){
 std::puts("rate,profile,midi,sharedperiod,peak,rms,count_gt_1e5,first_time,last_time,peak_time,grains_a,grains_b,analysis_different,synthesis_different,first_grain_mismatch,period_max_delta");
 for(double sr:{44100.,48000.,96000.})for(int profile:{2,3})for(int midi:{0,1})for(int shared:{0,1}){
  sattari::dsp::LivePitchEngine a,b; a.prepare(sr,128,profile==2?128:70,1100); b.prepare(sr,128,profile==2?128:70,1100);a.reset();b.reset();lead=&a.shifter;ga.clear();gb.clear();
  sattari::dsp::LiveCorrectionPlanner::Settings s; s.retuneMilliseconds=3;s.preserveVibrato=0;s.forcedTargetMidi=midi?72:-1;
  double phase=0,hz=midi?440:440*std::pow(2.,40./1200),peak=0,energy=0,perioddelta=0;int count=0,first=-1,last=-1,at=0,total=(int)(3.2*sr);
  std::vector<int> over; float l[128],r[128],lo[128],ro[128];
  for(int pos=0;pos<total;pos+=128){int n=std::min(128,total-pos);for(int i=0;i<n;i++){l[i]=(float)(.18*std::sin(phase));phase+=2*3.14159265358979323846*hz/sr;r[i]=-.9999f*l[i];}
   a.processCorrected(l,lo,n,s); double scale=std::pow(2.,a.getCorrectionCents()/1200.);
   if(shared){auto p=b.tracker.process(r,n);b.correctionResult=p;auto g=a.getPitchResult(); b.fallbackPeriod=a.fallbackPeriod;b.shifter.process(r,ro,n,scale,b.fallbackPeriod,g.voiced);}
   else b.process(r,ro,n,scale);
   perioddelta=std::max(perioddelta,std::abs(a.shifter.smoothedPeriod-b.shifter.smoothedPeriod));
   for(int i=0;i<n;i++){double e=std::abs(.9999*lo[i]+ro[i]);energy+=e*e;if(e>peak){peak=e;at=pos+i;}if(e>1e-5){over.push_back(pos+i);count++;if(first<0)first=pos+i;last=pos+i;}}
  }
  int ad=0,sd=0,fg=-1;for(size_t i=0;i<std::min(ga.size(),gb.size());i++){if(ga[i].analysis!=gb[i].analysis)ad++;if(ga[i].synthesis!=gb[i].synthesis){sd++;if(fg<0)fg=(int)i;}}
  std::printf("%.0f,%d,%d,%d,%.12g,%.12g,%d,%.9g,%.9g,%.9g,%zu,%zu,%d,%d,%d,%.12g\n",sr,profile,midi,shared,peak,std::sqrt(energy/total),count,first/sr,last/sr,at/sr,ga.size(),gb.size(),ad,sd,fg,perioddelta);
  if(shared==0){
   for(size_t i=0;i<std::min(ga.size(),gb.size());i++)if(ga[i].analysis!=gb[i].analysis)std::fprintf(stderr,"analysis rate%.0f profile%d midi%d grain%zu L%lld R%lld synthesis%lld\n",sr,profile,midi,i,ga[i].analysis,gb[i].analysis,ga[i].synthesis);
   for(size_t i=0;i<over.size();){size_t end=i+1;while(end<over.size()&&over[end]-over[end-1]<sr*.001)++end;std::fprintf(stderr,"burst rate%.0f profile%d midi%d first%d last%d count%zu seconds%.9f..%.9f\n",sr,profile,midi,over[i],over[end-1],end-i,over[i]/sr,over[end-1]/sr);i=end;}
  }
  if(fg>=0)std::fprintf(stderr,"rate%.0f profile%d midi%d shared%d first mismatched grain%d: L analysis%lld synth%lld period%.15g pos%.15g; R analysis%lld synth%lld period%.15g pos%.15g\n",sr,profile,midi,shared,fg,ga[fg].analysis,ga[fg].synthesis,ga[fg].period,ga[fg].position,gb[fg].analysis,gb[fg].synthesis,gb[fg].period,gb[fg].position);
 }
}
