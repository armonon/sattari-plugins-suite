#include "rubberband/RubberBandStretcher.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>
using RB=RubberBand::RubberBandStretcher;
constexpr double pi=3.1415926535897932384626433832795;
std::unique_ptr<RB> make(int rate,int cap) {
 const int options=RB::OptionProcessRealTime|RB::OptionEngineFiner|RB::OptionTransientsSmooth
  |RB::OptionDetectorSoft|RB::OptionPitchHighConsistency|RB::OptionPitchHighQuality|RB::OptionWindowRateConsistent;
 auto s=std::make_unique<RB>(rate,1,options,1.,1.);s->setMaxProcessSize(cap);s->setSourceFrameAlignment(true);
 s->setPitchScale(.5);(void)s->getStartDelay();s->setPitchScale(1.);s->reset();
 return s;
}
std::vector<float> render(RB& s,int rate,int cap,int fixture,bool reset,int block=128) {
 const double ratio=std::pow(2.,-7./12.);s.setPitchScale(ratio);s.setSourceFrameAlignment(true);if(reset)s.reset();
 s.setFormantOption(RB::OptionFormantShifted);s.setFormantScale(0.);s.setPitchScale(ratio);
 std::vector<float> zero(cap,0),output,chunk(8192);size_t trim=s.getStartDelay();
 auto drain=[&]{while(s.available()>0){float* dst=chunk.data();size_t n=s.retrieve(&dst,std::min(8192,s.available()));size_t skip=std::min(n,trim);trim-=skip;output.insert(output.end(),chunk.begin()+skip,chunk.begin()+n);}};
 // Same production whole-mix pad contract: push all pad first, drain after first input.
 for(size_t done=0,pad=s.getPreferredStartPad();done<pad;){size_t n=std::min(size_t(cap),pad-done);const float* p=zero.data();s.process(&p,n,false);done+=n;}
 const int total=int(.4*rate);std::vector<float> input(total);
 for(int i=0;i<total;++i){double ph=2*pi*233.3*i/rate;input[i]=float(fixture==0?.12*std::sin(ph):fixture==1?.12*(std::sin(ph)+.22*std::sin(2*ph)):.09*(std::sin(ph+.31)+.13*std::sin(3*ph)));}
 for(int at=0;at<total;at+=block){const int n=std::min(block,total-at);const float* p=input.data()+at;s.process(&p,n,false);drain();}
 return output;
}
bool compare(const char* label,int rate,int cap,int fixture,const std::vector<float>& a,const std::vector<float>& b) {
 double peak=0,energy=0;size_t at=0,count=std::min(a.size(),b.size()),different=0;bool finite=true;
 for(size_t i=0;i<count;++i){finite&=std::isfinite(a[i])&&std::isfinite(b[i]);double d=std::abs(double(a[i])-b[i]);energy+=d*d;different+=d!=0;if(d>peak){peak=d;at=i;}}
 const bool equal=finite&&count>0&&a.size()==b.size()&&peak==0;
 std::printf("%s direct_vendor rate=%d max_process=%d fixture=%d case=%s frames=%zu/%zu max=%.17g rms=%.17g peak_frame=%zu nonzero=%zu\n",equal?"PASS":"FAIL",rate,cap,fixture,label,a.size(),b.size(),peak,count?std::sqrt(energy/count):0,at,different);return equal;
}
int main(){bool all=true;for(const auto pair:{std::pair<int,int>{44100,512},{48000,512},{48000,622},{96000,512}})
 for(int fixture=0;fixture<3;++fixture){auto a=make(pair.first,pair.second);auto first=render(*a,pair.first,pair.second,fixture,true);
  auto repeat=render(*a,pair.first,pair.second,fixture,true);all=compare("repeat_reset",pair.first,pair.second,fixture,first,repeat)&&all;
  auto again=render(*a,pair.first,pair.second,fixture,true);all=compare("second_repeat_reset",pair.first,pair.second,fixture,repeat,again)&&all;
  auto fresh=make(pair.first,pair.second);auto freshResult=render(*fresh,pair.first,pair.second,fixture,true);all=compare("fresh_instance",pair.first,pair.second,fixture,first,freshResult)&&all;
  auto alternate=make(pair.first,pair.second);auto alternateResult=render(*alternate,pair.first,pair.second,fixture,true,64);all=compare("fresh_64vs128",pair.first,pair.second,fixture,first,alternateResult)&&all;
 }
 return all?0:1;
}
