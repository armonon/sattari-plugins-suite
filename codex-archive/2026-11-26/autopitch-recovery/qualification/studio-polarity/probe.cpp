#include <rubberband/RubberBandStretcher.h>
#include <CommonCrypto/CommonDigest.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
using RB=RubberBand::RubberBandStretcher;
int main()
{
    std::puts("rate,midi,ramp,phase,level,samples,signal_peak,residual_peak,signal_rms,residual_rms,tail_residual_peak,tail_residual_rms,peak_time,sha256");
    for(int rate:{48000,96000})for(int midi:{0,1})for(int ramp:{0,1})for(int phaseStart:{0,1})for(double level:{.045,.09,.18,.36})
    {
        const double sourceHz=midi?440.0:440.0*std::pow(2.0,40.0/1200);
        const double targetScale=midi?std::pow(2.0,3.0/12):std::pow(2.0,-40.0/1200);
        const int opts=RB::OptionProcessRealTime|RB::OptionEngineFiner|RB::OptionPitchHighConsistency
            |RB::OptionPitchHighQuality|RB::OptionTransientsSmooth|RB::OptionDetectorSoft|RB::OptionWindowShort;
        RB left(rate,1,opts,1.0,ramp?1.0:targetScale),right(rate,1,opts,1.0,ramp?1.0:targetScale);
        left.setMaxProcessSize(512);right.setMaxProcessSize(512);
        const int total=(int)(3.2*rate),block=128;
        std::vector<float> a(block),b(block),la(8192),ra(8192),lout,rout;
        const float* ap=a.data();const float* bp=b.data();float* lp=la.data();float* rp=ra.data();
        double phase=phaseStart*6.283185307179586*sourceHz/rate;
        for(int pos=0;pos<total;pos+=block)
        {
            const int n=std::min(block,total-pos);
            double scale=targetScale;
            if(ramp){const double t=pos/(double)rate;scale=t<.06?1.0:1.0+(targetScale-1.0)*(1.0-std::exp(-(t-.06)/.003));}
            left.setPitchScale(scale);right.setPitchScale(scale);
            for(int i=0;i<n;++i){a[i]=(float)(level*std::sin(phase));b[i]=-a[i];phase+=6.283185307179586*sourceHz/rate;}
            left.process(&ap,n,false);right.process(&bp,n,false);
            while(left.available()>0){int k=(int)left.retrieve(&lp,std::min(8192,left.available()));lout.insert(lout.end(),la.begin(),la.begin()+k);}
            while(right.available()>0){int k=(int)right.retrieve(&rp,std::min(8192,right.available()));rout.insert(rout.end(),ra.begin(),ra.begin()+k);}
        }
        if(lout.size()!=rout.size())return 2;
        double signalPeak=0,residualPeak=0,signalEnergy=0,residualEnergy=0,tailPeak=0,tailEnergy=0;size_t maxIndex=0,tailN=0;
        for(size_t i=0;i<lout.size();++i){double l=lout[i],r=rout[i],res=l+r;signalPeak=std::max(signalPeak,std::abs(l));signalEnergy+=l*l;residualEnergy+=res*res;if(std::abs(res)>residualPeak){residualPeak=std::abs(res);maxIndex=i;}if(i+(size_t)rate>=lout.size()){tailPeak=std::max(tailPeak,std::abs(res));tailEnergy+=res*res;++tailN;}}
        CC_SHA256_CTX ctx;CC_SHA256_Init(&ctx);CC_SHA256_Update(&ctx,lout.data(),(CC_LONG)(lout.size()*sizeof(float)));CC_SHA256_Update(&ctx,rout.data(),(CC_LONG)(rout.size()*sizeof(float)));unsigned char digest[CC_SHA256_DIGEST_LENGTH];CC_SHA256_Final(digest,&ctx);
        char hex[65];for(int i=0;i<32;++i)std::snprintf(hex+i*2,3,"%02x",digest[i]);
        std::printf("%d,%d,%d,%d,%.3f,%zu,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.7f,%s\n",rate,midi,ramp,phaseStart,level,lout.size(),signalPeak,residualPeak,std::sqrt(signalEnergy/lout.size()),std::sqrt(residualEnergy/lout.size()),tailPeak,std::sqrt(tailEnergy/tailN),maxIndex/(double)rate,hex);
    }
}
