#include <cmath>
#include <cstdio>
int main() {
  const double sr=48000, hop=1024, twopi=6.283185307179586476925286766559;
  for (int midi : {60,69,84,96,108}) {
    const double f=440.*std::pow(2.,(midi-69.)/12.);
    const int k=(int)std::lround(f/(sr/4096));
    double tmp=(f-k*(sr/4096))/(sr/4096);
    tmp*=twopi/4; tmp+=k*(twopi*hop/4096);
    float sum=0;
    for (long frame=1;frame<=long(120*60*sr/hop);++frame) {
      float prev=sum;
      sum+=(float)tmp; // Exact type/update used by production Poly renderer.
      for (int minute : {1,10,30,60,120}) if(frame==long(minute*60*sr/hop)) {
        double got=(double(sum)-double(prev))*sr/(twopi*hop);
        double cents=1200*std::log2(got/f);
        std::printf("midi=%d hz=%.6f minute=%d accumulator=%.9g actual_increment=%.9g implied_hz=%.6f cents=%+.6f\n",midi,f,minute,sum,double(sum)-prev,got,cents);
      }
    }
  }
}
