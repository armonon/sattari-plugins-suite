#include <sattari_audio_core/SattariYinDifference.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <random>
__attribute__((noinline)) double serial(const float*a,const float*b,int n){double s=0;for(int i=0;i<n;++i){double d=double(a[i])-double(b[i]);s+=d*d;}return s;}
__attribute__((noinline)) double parallel(const float*a,const float*b,int n){return sattari::dsp::yinSquaredDifference(a,b,n);}
int main(){std::array<float,2048>x;std::mt19937 rng(20261204);std::uniform_real_distribution<float>noise(-1,1);double maxerr=0;long cases=0;volatile double sink=0;
for(int fixture=0;fixture<64;++fixture){for(int i=0;i<2048;++i)x[i]=fixture%4==0?0:fixture%4==1?float(.18*sin(i*.028)*(1+.3*sin(i*.002))):fixture%4==2?float(.2*sin(i*.1)+.1*sin(i*.2)+.05*noise(rng)):noise(rng)*std::pow(10.0f,-fixture/10.f);for(int tau=1;tau<2047;++tau){double a=serial(x.data(),x.data()+tau,2048-tau),b=parallel(x.data(),x.data()+tau,2048-tau);double e=a==0?std::abs(b):std::abs(b-a)/a;maxerr=std::max(e,maxerr);++cases;if(e>8e-14){std::printf("FAIL fixture=%d tau=%d error=%.12g\n",fixture,tau,e);return 1;}}}
std::printf("PASS differences cases=%ld max_relative_error=%.12g\n",cases,maxerr);
for(int p=0;p<2;++p){auto t=std::chrono::steady_clock::now();for(int frame=0;frame<300;++frame){x[0]+=1e-8f;for(int tau=1;tau<=1372;++tau)sink=sink+(p?parallel(x.data(),x.data()+tau,2048-tau):serial(x.data(),x.data()+tau,2048-tau));}std::printf("%s seconds=%.6f checksum=%.8g\n",p?"parallel":"serial",std::chrono::duration<double>(std::chrono::steady_clock::now()-t).count(),double(sink));}}
