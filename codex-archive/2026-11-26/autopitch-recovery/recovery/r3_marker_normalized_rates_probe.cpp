#include "rubberband/RubberBandStretcher.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

std::pair<double,double> lag(const std::vector<float>& x,const std::vector<float>& y,int sr,double start=0.5,double length=2.0)
{
    const int stride=std::max(1,sr/4000);
    auto env=[&](const std::vector<float>& v){std::vector<double> e;double state=0;double a=std::exp(-1.0/(0.005*sr));for(size_t i=0;i<v.size();++i){state=a*state+(1-a)*v[i]*v[i];if(i%stride==0)e.push_back(std::sqrt(state));}return e;};
    auto a=env(x),b=env(y);int first=int(start*sr/stride),len=int(length*sr/stride),range=int(0.05*sr/stride),bestLag=0;double best=-1;
    for(int d=-range;d<=range;++d){double mx=0,my=0,xx=0,yy=0,xy=0;int offset=first+d;if(offset<0||offset+len>=int(b.size()))continue;for(int j=0;j<len;++j){double vx=a[first+j],vy=b[offset+j];mx+=vx;my+=vy;xx+=vx*vx;yy+=vy*vy;xy+=vx*vy;}double r=(xy-mx*my/len)/std::sqrt(std::max(1e-30,(xx-mx*mx/len)*(yy-my*my/len)));if(r>best){best=r;bestLag=d;}}
    return {bestLag*stride*1000.0/sr,best};
}

int main()
{
    using RB=RubberBand::RubberBandStretcher;constexpr int block=128;
    for(int sr : {32000,48000,88200,96000}) {
    for(bool aligned:{true})for(bool glide:{false,true})for(bool noise:{false,true})for(int semis:{-12,-7,0,7,12}){
        double target=std::pow(2.0,semis/12.0),scale=glide?1.0:target;
        RB r(sr,1,RB::OptionProcessRealTime|RB::OptionEngineFiner|RB::OptionWindowRateConsistent|
            RB::OptionPitchHighConsistency|RB::OptionPitchHighQuality|RB::OptionTransientsSmooth|RB::OptionDetectorSoft|
            0,1.0,scale);
        r.setMaxProcessSize(512);r.setSourceFrameAlignment(aligned);
        std::vector<float> input(sr*3),blockIn(block),chunk(8192),out;
        unsigned rng=38792391;
        for(size_t i=0;i<input.size();++i){double t=double(i)/sr,local=std::fmod(t,0.17);rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;
            if(noise)input[i]=local<0.04?float(0.25*(double(rng)/4294967296.0*2.0-1.0)):0.f;
            else if(local<0.08){double freqs[]={196.0,261.625565,329.627557,440.0};double phase=2*M_PI*freqs[int(t/0.17)%4]*t;double amp=std::max(0.0,std::min({1.0,local/.002,(.08-local)/.005}));input[i]=float(.18*amp*(std::sin(phase)+.35*std::sin(2*phase)+.15*std::sin(3*phase)));}}
        size_t trim=r.getStartDelay();
        auto drain=[&](){while(r.available()>0){float* p=chunk.data();int n=r.retrieve(&p,std::min(r.available(),8192));int skip=std::min(size_t(n),trim);trim-=skip;out.insert(out.end(),chunk.begin()+skip,chunk.begin()+n);}};
        for(size_t i=0,pad=r.getPreferredStartPad();i<pad;){int n=std::min(size_t(block),pad-i);const float* p=blockIn.data();r.process(&p,n,false);drain();i+=n;}
        for(size_t pos=0;pos<input.size();pos+=block){int n=std::min(size_t(block),input.size()-pos);const float* p=input.data()+pos;if(glide)scale+=(1.0-std::exp(-n/(.06*sr)))*(target-scale);r.setPitchScale(scale);r.process(&p,n,false);drain();}
        auto score=lag(input,out,sr);
        std::printf("sr=%d aligned=%d glide=%d material=%s semis=%+d lag=%+.2fms corr=%.3f\n",sr,aligned,glide,noise?"noise":"music",semis,score.first,score.second);
    }
}
}
