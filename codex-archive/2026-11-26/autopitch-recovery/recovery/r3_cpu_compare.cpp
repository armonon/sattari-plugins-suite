#include "rubberband/RubberBandStretcher.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <vector>

std::pair<double,double> lag(const std::vector<float>& x,const std::vector<float>& y,int sr,double start=0.5,double length=2.0)
{
    const int stride=std::max(1,sr/4000);
    auto env=[&](const std::vector<float>& v){std::vector<double> e;double state=0;double a=std::exp(-1.0/(0.005*sr));for(size_t i=0;i<v.size();++i){state=a*state+(1-a)*v[i]*v[i];if(i%stride==0)e.push_back(std::sqrt(state));}return e;};
    auto a=env(x),b=env(y);int first=int(start*sr/stride),len=int(length*sr/stride),range=int(0.05*sr/stride),bestLag=0;double best=-1;
    for(int d=-range;d<=range;++d){double mx=0,my=0,xx=0,yy=0,xy=0;int offset=first+d;if(offset<0||offset+len>=int(b.size()))continue;for(int j=0;j<len;++j){double vx=a[first+j],vy=b[offset+j];mx+=vx;my+=vy;xx+=vx*vx;yy+=vy*vy;xy+=vx*vy;}double r=(xy-mx*my/len)/std::sqrt(std::max(1e-30,(xx-mx*mx/len)*(yy-my*my/len)));if(r>best){best=r;bestLag=d;}}
    return {bestLag*stride*1000.0/sr,best};
}


std::vector<float> fixture(int sr,double seconds){std::vector<float> x(int(sr*seconds));for(size_t i=0;i<x.size();++i){double t=double(i)/sr;double d=std::remainder(t-.2,.4);double amp=.02+.18*std::exp(-.5*d*d/(.035*.035));x[i]=float(amp*std::sin(2*M_PI*440*t));}return x;}
std::vector<float> render(const std::vector<float>& input,int sr,double initial,bool dynamic,bool align){
  using RB=RubberBand::RubberBandStretcher;constexpr int block=128;double scale=initial;
  RB r(sr,1,RB::OptionProcessRealTime|RB::OptionEngineFiner|RB::OptionPitchHighConsistency,1.,initial);r.setMaxProcessSize(512);r.setSourceFrameAlignment(align);
  std::vector<float> zeros(block),chunk(8192),out;size_t trim=r.getStartDelay();auto drain=[&](){while(r.available()>0){float* p=chunk.data();int n=r.retrieve(&p,std::min(r.available(),8192));int skip=std::min(size_t(n),trim);trim-=skip;out.insert(out.end(),chunk.begin()+skip,chunk.begin()+n);}};
  for(size_t i=0,pad=r.getPreferredStartPad();i<pad;){int n=std::min(size_t(block),pad-i);const float* p=zeros.data();r.process(&p,n,false);drain();i+=n;}
  for(size_t pos=0;pos<input.size();pos+=block){int n=std::min(size_t(block),input.size()-pos);double t=double(pos)/sr;double target=dynamic?(t<5?1.:t<10?.5:t<15?2.:.5):initial;scale+=(1-std::exp(-n/(.06*sr)))*(target-scale);r.setPitchScale(scale);const float* p=input.data()+pos;r.process(&p,n,false);drain();}return out;
}

int main(){for(int sr:{48000,96000})for(double ratio:{.5,1.,2.}){auto input=fixture(sr,40);auto start=std::clock();auto output=render(input,sr,ratio,false,true);double cpu=double(std::clock()-start)/CLOCKS_PER_SEC;std::printf("sr=%d ratio=%.1f cpu_seconds=%.6f audio_seconds=40 single_channel_cpu_percent=%.3f output=%zu\n",sr,ratio,cpu,cpu/40*100,output.size());}}
