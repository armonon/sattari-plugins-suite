#include <sattari_audio_core/SattariLivePitchEngine.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
constexpr double pi=3.14159265358979323846;
double amplitude(const std::vector<float>& y,int start,double sr,double hz){double re=0,im=0,sum=0;int n=int(y.size())-start;for(int i=0;i<n;++i){double w=.5-.5*std::cos(2*pi*i/(n-1)),p=2*pi*hz*i/sr;sum+=w;re+=w*y[size_t(start+i)]*std::cos(p);im-=w*y[size_t(start+i)]*std::sin(p);}return 2*std::sqrt(re*re+im*im)/sum;}
int main(){for(double sr:{44100.,48000.,96000.})for(double region:{.37,.41,.46})for(double ratio:{1.5,2.}){
 constexpr double fundamental=197.3;const int harmonic=int(std::round(region*sr/fundamental));const double carrier=harmonic*fundamental,folded=sr-carrier*ratio,target=ratio*fundamental;int n=int(sr*1.2);std::vector<float>x(n),y(n);for(int i=0;i<n;++i)x[size_t(i)]=float(.15*std::sin(2*pi*fundamental*i/sr)+.03*std::sin(2*pi*carrier*i/sr));sattari::dsp::LiveEpochShifter e;e.prepare(sr,70,1100,128);for(int i=0;i<n;i+=128)e.process(x.data()+i,y.data()+i,std::min(128,n-i),ratio,sr/fundamental,true);
 double alias=0;for(double delta:{-2.,-1.,0.,1.,2.})alias=std::max(alias,amplitude(y,int(.3*sr),sr,folded+delta));double gap=std::abs(folded/target-std::round(folded/target))*target;double peak=0;for(float v:y)peak=std::max(peak,std::abs(double(v)));std::printf("%.0f,%d,%.2f,%.6f,%.6f,%.12g,%.12g\n",sr,harmonic,ratio,folded,gap,alias,peak);
}}
