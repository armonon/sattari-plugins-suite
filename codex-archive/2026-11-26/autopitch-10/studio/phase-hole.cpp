#include "src/finer/R3Stretcher.h"
#include <vector>
#include <cstdio>
using namespace RubberBand;
int main(){
 Log log([](const char*){},[](const char*,double){},[](const char*,double,double){});
 const int size=2048,n=size/2+1; const double rate=48000;
 GuidedPhaseAdvance a({size,rate,1,true},log),b({size,rate,1,true},log);
 Guide guide({rate,true},log); Guide::Guidance g{};
 g.fftBandCount=1;g.fftBands[0]={size,0,rate/2};g.phaseLockBandCount=1;g.phaseLockBands[0]={1,.98,0,rate/2};
 const Guide::Guidance* gp=&g;
 std::vector<double> mag(n),prev(n),pa(n),pb(n),oa(n),ob(n);
 double* ap=oa.data();double* bp=ob.data();const double* mp=mag.data();const double* pp=prev.data();const double* ia=pa.data();const double* ib=pb.data();
 for(int frame=0;frame<4;++frame){
  prev=mag;
  std::fill(mag.begin(),mag.end(),0.0);
  mag[20]=1.;mag[21]=.2;mag[22]=frame%2?2.:0;mag[23]=.2;
  for(int i=0;i<n;++i){pa[i]=mag[i]>0?princarg(.11*i+.2*frame):0;pb[i]=mag[i]>0?princarg(pa[i]+M_PI):0;}
  a.advance(&ap,&mp,&ia,&pp,guide.getConfiguration(),&gp,false,256,237);
  b.advance(&bp,&mp,&ib,&pp,guide.getConfiguration(),&gp,false,256,237);
  double error=0;for(int i=0;i<n;++i)if(mag[i]>0)error=std::max(error,std::abs(princarg(oa[i]-ob[i]-M_PI)));
  printf("frame %d error %.9g\n",frame,error);
 }
}
