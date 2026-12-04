#include <sattari_audio_core/SattariLivePitchEngine.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <type_traits>
#include <vector>

namespace {
using namespace sattari::dsp;
constexpr double pi = 3.14159265358979323846;
int checks=0, failures=0;
void check(bool pass, const char* label) {
    ++checks; if (!pass) ++failures;
    std::printf("%s %s\n",pass?"PASS":"FAIL",label);
}
template<class Engine> int nextCount(Engine& e,int remaining) {
    if constexpr(std::is_same_v<Engine,ExtremeLivePitchEngine>)
        return std::min(remaining,e.getSamplesUntilControlUpdate());
    return std::min(remaining,128);
}
struct Output {std::vector<float> left,right;bool linked=true;};
template<class Engine> Output proportional(double sr,double floor,float factor,bool midi,bool handover,bool linked) {
    Engine a,b;a.prepare(sr,128,floor,1100);b.prepare(sr,128,floor,1100);a.reset();b.reset();
    LiveCorrectionPlanner::Settings s;s.retuneMilliseconds=3;s.preserveVibrato=0;s.forcedTargetMidi=midi?72:-1;
    const int total=(int)(3.2*sr);Output out;out.left.resize(total);out.right.resize(total);
    double phase=0,hz=midi?440:440*std::pow(2.,40./1200.);
    std::array<float,128> l{},r{},lo{},ro{};
    for(int pos=0;pos<total;) {
        const bool rightLead=handover && ((int)(pos/(.7*sr))%2==1);
        Engine& lead=rightLead?b:a;Engine& follower=rightLead?a:b;
        int n=nextCount(lead,total-pos);
        for(int i=0;i<n;++i){l[i]=(float)(.18*std::sin(phase));phase+=2*pi*hz/sr;r[i]=factor*l[i];}
        lead.processCorrected(rightLead?r.data():l.data(),rightLead?ro.data():lo.data(),n,s);
        if(linked) out.linked &= follower.processFollowing(rightLead?l.data():r.data(),rightLead?lo.data():ro.data(),n,lead);
        else follower.process(rightLead?l.data():r.data(),rightLead?lo.data():ro.data(),n,std::pow(2.,lead.getCorrectionCents()/1200.));
        for(int i=0;i<n;++i){out.left[pos+i]=lo[i];out.right[pos+i]=ro[i];}
        pos+=n;
    }
    return out;
}
double structure(const Output& out,double factor){double peak=0;for(size_t i=0;i<out.left.size();++i)peak=std::max(peak,std::abs(factor*out.left[i]-out.right[i]));return peak;}
double rms(const std::vector<float>& x){double e=0;for(float v:x)e+=v*v;return std::sqrt(e/x.size());}
double hz(const std::vector<float>& x,double sr) {
    double first=0,last=0;int n=0;
    for(int i=(int)(x.size()-sr);i+1<(int)x.size();++i)if(x[i]<=0&&x[i+1]>0){double p=i-x[i]/(x[i+1]-x[i]);if(n++==0)first=p;last=p;}
    return (n-1)*sr/(last-first);
}
template<class Engine> void proportionalCases(double sr,double floor,const char* name) {
    for(bool midi:{false,true})for(float factor:{1.f,-1.f,-.9999f,.37f,-.1f})for(bool handover:{false,true}) {
        auto out=proportional<Engine>(sr,floor,factor,midi,handover,true);
        // Existing fixture uses decimal .9999 rather than the float multiplier;
        // retain that exact strict residual gate for the historical failure.
        double expected=factor==-.9999f?-.9999:(double)factor;
        double err=structure(out,expected),freq=hz(out.left,sr),target=midi?440*std::pow(2.,3./12.):440;
        double cents=1200*std::log2(freq/target);
        bool finite=true;for(float v:out.left)finite&=std::isfinite(v);for(float v:out.right)finite&=std::isfinite(v);
        bool pass=out.linked&&finite&&err<=1e-5&&rms(out.left)>.04&&std::abs(cents)<=20;
        char label[256];std::snprintf(label,sizeof(label),"%s %.0f %s gain=%.7g handover=%d residual=%.9g cents=%.6g",name,sr,midi?"MIDI":"auto",factor,handover,err,cents);check(pass,label);
    }
}
// Multiple followers render unrelated inputs under one actual common time map.
// Linearity proves samples are retained per-channel (no mono projection), and
// a silent follower must remain exactly silent regardless of the leader signal.
template<class Engine> void independentAudio(double sr,double floor,const char* name) {
    Engine lead,a,b,sum,zero;for(auto* e:{&lead,&a,&b,&sum,&zero})e->prepare(sr,128,floor,1100);
    LiveCorrectionPlanner::Settings s;s.forcedTargetMidi=72;s.retuneMilliseconds=3;s.preserveVibrato=0;
    std::array<float,128> l{},x{},y{},z{},sil{},ol{},ox{},oy{},oz{},os{};
    double error=0,silence=0,difference=0,energy=0;bool valid=true;
    for(int pos=0;pos<(int)(1.5*sr);) {
        int n=nextCount(lead,(int)(1.5*sr)-pos);
        for(int i=0;i<n;++i){double t=(pos+i)/sr;l[i]=(float)(.18*std::sin(2*pi*440*t));x[i]=(float)(.14*std::sin(2*pi*311*t)+.03*std::sin(2*pi*1493*t));y[i]=(float)(.1*std::sin(2*pi*701*t+.72));z[i]=.3f*x[i]+.4f*y[i];sil[i]=0;}
        lead.processCorrected(l.data(),ol.data(),n,s);
        valid&=a.processFollowing(x.data(),ox.data(),n,lead)&&b.processFollowing(y.data(),oy.data(),n,lead)&&sum.processFollowing(z.data(),oz.data(),n,lead)&&zero.processFollowing(sil.data(),os.data(),n,lead);
        for(int i=0;i<n;++i){error=std::max(error,std::abs(.3*ox[i]+.4*oy[i]-oz[i]));silence=std::max(silence,std::abs((double)os[i]));difference+=std::abs(ox[i]-oy[i]);energy+=ox[i]*ox[i];}
        pos+=n;
    }
    char label[256];std::snprintf(label,sizeof(label),"%s %.0f independent-audio linearity=%.9g silent-peak=%.9g",name,sr,error,silence);check(valid&&error<2e-6&&silence==0&&difference>100&&energy>10,label);
    lead.reset();a.reset();float in[128]{},out[128]{};int n=nextCount(lead,128);lead.processCorrected(in,out,n,s);
    check(!a.processFollowing(in,out,n-1,lead)&&a.processFollowing(in,out,n,lead),"mismatched interval rejected without consuming follower state");
}
}
int main() {
    for(double sr:{44100.,48000.,96000.}) {
        proportionalCases<LivePitchEngine>(sr,128,"Ultra");proportionalCases<LivePitchEngine>(sr,70,"Range");proportionalCases<ExtremeLivePitchEngine>(sr,70,"Extreme");
        independentAudio<LivePitchEngine>(sr,128,"Ultra");independentAudio<LivePitchEngine>(sr,70,"Range");independentAudio<ExtremeLivePitchEngine>(sr,70,"Extreme");
    }
    // Positive controls: reproducing the historical unfixed path prevents this
    // regression contract from silently becoming an insensitive fixture.
    for(auto cfg:{std::array<double,2>{44100,128},std::array<double,2>{48000,70},std::array<double,2>{96000,128},std::array<double,2>{96000,70}}) {
        auto old=proportional<LivePitchEngine>(cfg[0],cfg[1],-.9999f,false,false,false);double err=structure(old,-.9999);
        char label[160];std::snprintf(label,sizeof(label),"legacy independent epoch positive-control %.0f floor%.0f residual=%.9g",cfg[0],cfg[1],err);check(err>1e-3,label);
    }
    std::printf("Linked Live stereo: %d checks, %d failures\n",checks,failures);return failures?1:0;
}
