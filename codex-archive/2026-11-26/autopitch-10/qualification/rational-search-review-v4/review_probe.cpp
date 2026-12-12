#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <initializer_list>
#include "functions.inc"
static unsigned long long checks=0, failures=0;
static void check(double ratio,int limit) {
 int a=0,b=0,c=0,d=0;referencePick(ratio,limit,a,b);batchedPick(ratio,limit,c,d);++checks;
 if(a!=c||b!=d){if(failures++<16)std::printf("FAIL ratio=%.17g limit=%d original=%d/%d proposed=%d/%d\n",ratio,limit,a,b,c,d);}
}
int main() {
 const double inf=std::numeric_limits<double>::infinity(),nan=std::numeric_limits<double>::quiet_NaN();
 for(int limit:{-7,-1,0,1,2,3,7,31,64,511})
  for(double ratio:{-inf,nan,-10.,-1.,-.001,-0.,0.,std::nextafter(0.,1.),1e-12,1e-9,1e-8,.5,1.,2.,16.})check(ratio,limit);
 for(int limit=1;limit<=64;++limit) for(int denominator=1;denominator<=24;++denominator)
  for(int numerator=0;numerator<=3*denominator;++numerator) {
   const double base=double(numerator)/denominator;
   for(double center:{base-1e-9,base,base+1e-9})
    for(double value:{std::nextafter(center,-inf),center,std::nextafter(center,inf)})check(value,limit);
  }
 for(double ratio:{.25,.5,std::sqrt(.5),1.,std::sqrt(2.),(1.+std::sqrt(5.))/2.,2.,3.141592653589793,8.,16.})
  check(ratio,std::numeric_limits<int>::max());
 std::printf("SUMMARY independent_rational_review checks=%llu failures=%llu\n",checks,failures);
 return failures?1:0;
}
