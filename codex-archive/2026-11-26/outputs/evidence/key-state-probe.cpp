#include "SongKeyProcessor.h"
#include <cstdio>
#include <cmath>
int main() {
 setenv("SATTARI_SESSION_ID", "review-key-lock-20261126", 1);
 juce::ScopedJuceInitialiser_GUI init;
 SattariSongKeyAudioProcessor p;
 p.prepareToPlay(48000,512); p.releaseResources();
 double t=0; int analysis=0;
 for(int b=0;b<1600;b++) {
  juce::AudioBuffer<float> a(2,512); juce::MidiBuffer m;
  for(int i=0;i<512;i++,t+=1.0/48000.0) {
   double v=0; for(double hz:{391.995436,493.883301,587.329536})v+=.2*sin(juce::MathConstants<double>::twoPi*hz*t);
   a.setSample(0,i,(float)v); a.setSample(1,i,(float)v);
  }
  p.processBlock(a,m); analysis+=512;
  if(analysis>=2048){p.serviceLiveAnalysis();analysis=0;}
 }
 p.setSessionLocked(true);
 auto before=p.detected(); juce::MemoryBlock state; p.getStateInformation(state);
 SattariSongKeyAudioProcessor restored; restored.setStateInformation(state.getData(),(int)state.getSize());
 auto after=restored.detected();
 printf("before valid=%d root=%d minor=%d locked=%d lockedRoot=%d lockRequested=%d\n",before.valid,before.root,before.minor,before.sessionLocked,before.lockedRoot,before.lockRequested);
 printf("after valid=%d root=%d minor=%d locked=%d lockedRoot=%d lockRequested=%d\n",after.valid,after.root,after.minor,after.sessionLocked,after.lockedRoot,after.lockRequested);
 p.unlockSession();
 return before.sessionLocked && before.lockedRoot==7 && after.lockRequested && !after.sessionLocked ? 0 : 1;
}
