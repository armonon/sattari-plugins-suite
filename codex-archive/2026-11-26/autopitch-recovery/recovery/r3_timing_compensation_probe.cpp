#include "rubberband/RubberBandStretcher.h"
#include <cmath>
#include <cstdio>
#include <vector>
#include <algorithm>

int main()
{
    using RB=RubberBand::RubberBandStretcher;
    constexpr int sr=48000, block=128;
    for (bool compensate : {false,true}) for (bool padded : {true}) for (bool glide : {true}) for (double ratio : {0.5,0.667419927,1.0,1.498307077,2.0}) {
        RB r(sr,1,RB::OptionProcessRealTime|RB::OptionEngineFiner|RB::OptionWindowShort|
                 RB::OptionPitchHighConsistency|RB::OptionPitchHighQuality|
                 RB::OptionTransientsSmooth|RB::OptionDetectorSoft,1.0,glide?1.0:ratio);
        r.setMaxProcessSize(512);
        double scale=glide?1.0:ratio;
        std::vector<float> in(block),chunk(8192),out;
        size_t trim=padded?r.getStartDelay():0;
        auto drain=[&](){while(r.available()>0){float* op=chunk.data();int n=r.retrieve(&op,std::min(r.available(),8192));int skip=std::min(trim,size_t(n));trim-=skip;out.insert(out.end(),chunk.begin()+skip,chunk.begin()+n);}};
        if(padded) for(size_t p=0,remaining=r.getPreferredStartPad();p<remaining;){int n=std::min(size_t(block),remaining-p);const float* ip=in.data();r.process(&ip,n,false);drain();p+=n;}
        double previousDelay=r.getStartDelay();
        double inputWeight=0,inputMoment=0;
        for(int pos=0;pos<sr*3;pos+=block){
            for(int i=0;i<block;++i){
                double t=double(pos+i)/sr;
                in[i]=(t>=1.0&&t<1.08)?float(0.2*std::sin(2.0*M_PI*440*t)):0.f;
                inputWeight+=in[i]*in[i];inputMoment+=(pos+i)*in[i]*in[i];
            }
            if(glide) scale+=(1.0-std::exp(-double(block)/(0.06*sr)))*(ratio-scale);
            r.setPitchScale(scale);
            if(compensate) { double nextDelay=r.getStartDelay(); r.setTimeRatio(std::max(0.1,1.0-(nextDelay-previousDelay)/block)); previousDelay=nextDelay; }
            const float* ip=in.data();r.process(&ip,block,false);
            drain();
        }
        double w=0,m=0;
        for(size_t n=0;n<out.size();++n){w+=double(out[n])*out[n];m+=n*double(out[n])*out[n];}
        std::printf("compensate=%d padtrim=%d glide=%d ratio=%.9f API_start_delay=%zu stream_energy_centre_offset=%.3f samples (%.3f ms) output_samples=%zu\n",compensate,padded,glide,ratio,r.getStartDelay(),m/w-inputMoment/inputWeight,(m/w-inputMoment/inputWeight)*1000/sr,out.size());
    }
}
