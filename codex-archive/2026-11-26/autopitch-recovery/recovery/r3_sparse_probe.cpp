#include "rubberband/RubberBandStretcher.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
#include <numeric>
struct Event {double centre, rise25, rise50, rise75;};
Event measure(const std::vector<float>& v,int sr,double start,double duration){
    const int a=std::max(0,int((start-.06)*sr)),b=std::min(int(v.size()),int((start+duration+.06)*sr));
    double w=0,m=0;std::vector<double> e;double state=0,alpha=std::exp(-1./(.003*sr));
    for(int i=a;i<b;++i){double q=double(v[i])*v[i];w+=q;m+=i*q;state=alpha*state+(1-alpha)*q;e.push_back(std::sqrt(state));}
    double peak=*std::max_element(e.begin(),e.end());
    auto crossing=[&](double fraction){for(size_t i=1;i<e.size();++i)if(e[i]>=fraction*peak)return (a+i-1+(fraction*peak-e[i-1])/(e[i]-e[i-1]))*1000/sr;return -1.;};
    return {m/w*1000/sr,crossing(.25),crossing(.5),crossing(.75)};
}
void stats(std::vector<double> v,const char* label){std::sort(v.begin(),v.end());std::printf(" %s[min/med/max]=%+.2f/%+.2f/%+.2f",label,v.front(),v[v.size()/2],v.back());}
int main(){using RB=RubberBand::RubberBandStretcher;constexpr int sr=48000,block=128;
    const std::vector<double> starts{.413,.717,1.127,1.483,1.901,2.373,2.817,3.283};
    for(bool aligned:{false,true})for(bool glide:{false,true})for(bool noise:{false,true})for(int semis:{-12,-7,0,7,12}){
      double target=std::pow(2.,semis/12.),scale=glide?1.:target,duration=noise?.04:.08;
      RB r(sr,1,RB::OptionProcessRealTime|RB::OptionEngineFiner|RB::OptionWindowShort|RB::OptionPitchHighConsistency|RB::OptionPitchHighQuality|RB::OptionTransientsSmooth|RB::OptionDetectorSoft|(aligned?0x40000000:0),1.,scale);r.setMaxProcessSize(512);
      std::vector<float> input(sr*4),zeros(block),chunk(8192),out;unsigned rng=87362;
      for(size_t event=0;event<starts.size();++event)for(int i=int(starts[event]*sr);i<int((starts[event]+duration)*sr);++i){double t=double(i)/sr,local=t-starts[event];rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;
        if(noise)input[i]=float(.25*(double(rng)/4294967296.*2.-1.));else{double freqs[]={196,261.625565,329.627557,440};double p=2*M_PI*freqs[event%4]*t;double amp=std::max(0.,std::min({1.,local/.002,(.08-local)/.005}));input[i]=float(.18*amp*(std::sin(p)+.35*std::sin(2*p)+.15*std::sin(3*p)));}}
      size_t trim=r.getStartDelay();auto drain=[&](){while(r.available()>0){float* p=chunk.data();int n=r.retrieve(&p,std::min(r.available(),8192));int skip=std::min(size_t(n),trim);trim-=skip;out.insert(out.end(),chunk.begin()+skip,chunk.begin()+n);}};
      for(size_t i=0,pad=r.getPreferredStartPad();i<pad;){int n=std::min(size_t(block),pad-i);const float* p=zeros.data();r.process(&p,n,false);drain();i+=n;}
      for(size_t pos=0;pos<input.size();pos+=block){int n=std::min(size_t(block),input.size()-pos);if(glide)scale+=(1-std::exp(-n/(.06*sr)))*(target-scale);r.setPitchScale(scale);const float* p=input.data()+pos;r.process(&p,n,false);drain();}
      std::vector<double> c,r25,r50,r75;for(double start:starts){auto x=measure(input,sr,start,duration),y=measure(out,sr,start,duration);c.push_back(y.centre-x.centre);r25.push_back(y.rise25-x.rise25);r50.push_back(y.rise50-x.rise50);r75.push_back(y.rise75-x.rise75);}
      std::printf("aligned=%d glide=%d material=%s semis=%+d",aligned,glide,noise?"noise":"music",semis);stats(c,"centroid");stats(r25,"rise25");stats(r50,"rise50");stats(r75,"rise75");std::printf("\n");
    }
}
