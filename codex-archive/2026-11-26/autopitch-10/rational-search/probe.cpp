#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <chrono>
#include <limits>
#include <vector>
#include "functions.inc"
static std::uint64_t cases=0,failures=0;
static void compare(double r,int bound) {
 int an=0,ad=0,bn=0,bd=0; referencePick(r,bound,an,ad);batchedPick(r,bound,bn,bd);++cases;
 if(an!=bn||ad!=bd){if(failures++<16)std::printf("FAIL r=%.17g bound=%d reference=%d/%d batched=%d/%d\n",r,bound,an,ad,bn,bd);}
}
int main(){
 for(double r:{.25,.5,1.,1.5,2.,8.})compare(r,std::numeric_limits<int>::max());
 const int bounds[]={1,2,3,7,31,511,1024,12345,47999,48000,95999,96000,192000};
 for(int bound:bounds){
  for(int den=1;den<=96;++den)for(int num=std::max(1,den/2);num<=2*den;++num){
   const double r=double(num)/den;
   for(double v:{r,std::nextafter(r,0.),std::nextafter(r,4.),r-1e-9,r+1e-9})compare(v,bound);
  }
  for(int power=1;power<=17;++power)for(int digit=1;digit<=9;++digit){
   const double d=digit*std::pow(10.,-power);
   for(double center:{.5,1.,2.,4.,8.})for(double r:{center-d,center+d})if(r>0)compare(r,bound);
  }
  std::uint64_t state=0x8da6d3919a31d792ULL;
  for(int i=0;i<40000;++i){state=state*6364136223846793005ULL+1442695040888963407ULL;const double u=double(state>>11)*0x1.0p-53;compare(i%5?std::exp2(2*u-1):std::exp2(8*u-4),bound);}
 }
 std::printf("SUMMARY cases=%llu failures=%llu\n",(unsigned long long)cases,(unsigned long long)failures);
 volatile std::uint64_t sink=0;
 auto timed=[&](bool fast,const std::vector<double>& ratios,int repetitions){auto t=std::chrono::steady_clock::now();for(int k=0;k<repetitions;++k)for(double r:ratios){int n,d;if(fast)batchedPick(r,96000,n,d);else referencePick(r,96000,n,d);sink+=std::uint64_t(n)+d;}return std::chrono::duration<double>(std::chrono::steady_clock::now()-t).count();};
 std::vector<double> near={1.-1e-7,1.+1e-7,1.-1e-6,1.+1e-6,1.-1e-5,1.+1e-5,.5+1e-7,2.-1e-7};
 std::vector<double> broad;for(int i=1;i<=256;++i)broad.push_back(std::exp2(2.*i/257.-1.));
 for(const auto& pair:{std::pair<const char*,std::vector<double>>{"near",near},{"broad",broad}}){double old=timed(false,pair.second,20),fresh=timed(true,pair.second,20);std::printf("TIMING set=%s reference_seconds=%.9g batched_seconds=%.9g speedup=%.6g sink=%llu\n",pair.first,old,fresh,old/fresh,(unsigned long long)sink);}
 return failures?1:0;
}
