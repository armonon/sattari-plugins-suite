#include <sattari_audio_core/SattariLivePitchEngine.h>
#include <cmath>
#include <cstdio>
#include <vector>
int main(){for(double sr:{44100.,48000.,96000.})for(double fraction:{.37,.41,.46})for(double ratio:{1.5,2.}){
 sattari::dsp::ExtremePitchShifter s;s.prepare(sr,128);s.setWideCycleAlignment(true);s.setControl(ratio,true,97./fraction,1,true);
 std::vector<float>x((int)(sr*.4)),y(x.size());for(int i=0;i<(int)x.size();++i)x[i]=float(.2*std::sin(6.2831853071795864769*fraction*i));
 for(int i=0;i<(int)x.size();i+=128)s.render(x.data()+i,y.data()+i,std::min(128,(int)x.size()-i));
 double energy=0,peak=0;int n=0;for(int i=(int)(.2*sr);i<(int)y.size();++i){energy+=double(y[i])*y[i];peak=std::max(peak,std::abs(double(y[i])));++n;}
 // The requested shifted tone lies above Nyquist in all cases. Any output
 // energy therefore bounds aliased energy plus unwanted cycle sidebands.
 std::printf("%.0f,%.2f,%.2f,%.12g,%.12g\n",sr,fraction,ratio,std::sqrt(energy/n),peak);
}}
