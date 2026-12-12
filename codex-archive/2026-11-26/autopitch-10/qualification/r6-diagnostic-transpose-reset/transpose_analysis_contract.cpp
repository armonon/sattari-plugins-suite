#define main originalContractMain
#include "/Users/lillypad/Documents/Codex/2026-11-26/i-w/work/autopitch-recovery/source/plugins/auto-pitch/tests/transpose_analysis_contract.cpp"
#undef main

void compareDiagnostic(const char* label,double rate,const Render& a,const Render& b) {
 double max=0,energy=0;size_t at=0,nonzero=0;for(size_t i=0;i<a.samples.size();++i){double d=std::abs(double(a.samples[i])-b.samples[i]);energy+=d*d;if(d>max){max=d;at=i;}nonzero+=d!=0;}
 std::printf("DIAGNOSTIC rate=%.0f case=%s max=%.17g rms=%.17g frame=%zu channel=%zu nonzero=%zu finite=%d/%d a=%.17g b=%.17g\n",rate,label,max,std::sqrt(energy/a.samples.size()),at/2,at%2,nonzero,a.finite,b.finite,double(a.samples[at]),double(b.samples[at]));
}
int main(){juce::ScopedJuceInitialiser_GUI init;
 for(double rate:{44100.,48000.,96000.}){
  Processor p;Head h;configure(p,h,rate);set(p,"xposeSemis",-7);resetAtStart(p,h);
  auto first=seconds(p,h,.4,233.3,{64});resetAtStart(p,h);auto repeat=seconds(p,h,.4,233.3,{64});
  compareDiagnostic("same-ratio-repeat-reset-fixed",rate,first,repeat);
  resetAtStart(p,h);auto fragmented=seconds(p,h,.4,233.3,{1,63,127,17,512,95,256});
  compareDiagnostic("same-ratio-reset-fragmented",rate,repeat,fragmented);
  set(p,"xposeSemis",12);resetAtStart(p,h);seconds(p,h,.3,220.7);
  set(p,"xposeSemis",-7);resetAtStart(p,h);auto changed=seconds(p,h,.4,233.3,{64});
  resetAtStart(p,h);auto changedRepeat=seconds(p,h,.4,233.3,{64});
  compareDiagnostic("changed-ratio-reset-vs-repeat-fixed",rate,changed,changedRepeat);
  Processor fresh;Head hf;configure(fresh,hf,rate);set(fresh,"xposeSemis",-7);resetAtStart(fresh,hf);auto freshFragments=seconds(fresh,hf,.4,233.3,{1,63,127,17,512,95,256});
  compareDiagnostic("fresh-instance-partition",rate,first,freshFragments);
  finish(p);finish(fresh);
 }
}
