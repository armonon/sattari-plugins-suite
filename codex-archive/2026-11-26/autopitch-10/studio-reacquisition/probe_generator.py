from pathlib import Path
import hashlib,subprocess,json
root=Path('/Users/lillypad/Documents/Codex/2026-11-26/i-w/work/autopitch-recovery/source')
out=root.parent.parent/'autopitch-10/studio-reacquisition'
prefix=r'''
#include <array>
#include <vector>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <sattari_audio_core/SattariYinDifference.h>
namespace juce { template<class T> T jlimit(T a,T b,T v){return std::clamp(v,a,b);} }
constexpr int pitchFrameSize=2048,pitchHopSize=256;
constexpr double minVoiceHz=70,maxVoiceHz=950,silenceRms=.0045,minConfidence=.58;
struct SattariAutoPitchAudioProcessor {
 struct PitchFrame {double rms=0,frequencyHz=0,midi=0,confidence=0;bool voiced=false;};
 double currentSampleRate=48000,low=90,high=850;
 std::vector<float> pitchFrameBuffer=std::vector<float>(pitchFrameSize,0);
 int pitchWriteIndex=0;PitchFrame lastPitchFrame;
 double studioPendingPitchHz=0;int studioPendingPitchSamples=0;
 void resetStudioPitchContinuity(){studioPendingPitchHz=0;studioPendingPitchSamples=0;}
 void voicedRangeHzForSource(double&a,double&b)const{a=low;b=high;}
 double currentReferenceHz()const{return440.;}
 static double midiFromHz(double hz,double ref){return69.+12.*std::log2(hz/ref);}
 PitchFrame analyseCurrentPitchFrame() QUALIFIER;
 void reset(){std::fill(pitchFrameBuffer.begin(),pitchFrameBuffer.end(),0.f);pitchWriteIndex=0;lastPitchFrame={};resetStudioPitchContinuity();}
};
'''.replace('return440','return 440').replace('return69','return 69')
main=r'''
struct Case{const char*name;double a,b;int shape;double noise;bool gap=false,reset=false,glitch=false;};
double wave(double p,int s){if(s==1)return.65*sin(p)+.25*sin(2*p)+.1*sin(3*p);if(s==2)return.7*sin(2*p)+.3*sin(3*p);if(s==3)return.1*sin(p)+.9*sin(2*p);return sin(p);}
int main(){int passed=0,total=0;
 const Case cases[]={{"up",220,440,0,0},{"down",440,220,0,0},{"major7",220,392,0,0},{"fifth",220,330,0,0},{"up-rich",220,440,1,0},{"down-rich",440,220,1,0},{"up-missing",220,440,2,0},{"down-missing",440,220,2,0},{"up-second",220,440,3,0},{"down-second",440,220,3,0},{"stationary-second",220,220,3,0},{"stationary-missing",220,220,2,0},{"stationary-noise012",220,220,1,.12},{"stationary-noise035",220,220,1,.35},{"stationary-noise060",220,220,1,.60},{"up-noise035",220,440,1,.35},{"down-noise035",440,220,1,.35},{"silence",220,440,0,0,true},{"reset",220,440,0,0,false,true},{"glitch",220,440,0,0,false,false,true},{"lowedge",100,200,1,0},{"highedge",420,840,1,0}};
 for(double rate:{44100.,48000.,96000.})for(auto c:cases){++total;SattariAutoPitchAudioProcessor p;p.currentSampleRate=rate;double phase=0,worst=0;int voiced=0,correct=0,count=0,glitches=0;unsigned rng=0x9219f23;const int change=int(.3*rate),gap=c.gap?int(.1*rate):0,deadline=change+gap+4096+768,end=deadline+int(.22*rate);
 for(int n=0;n<end;++n){if(c.reset&&n==change)p.reset();double hz=n<change?c.a:c.b;if(c.glitch&&n>=change+512)hz=c.a;phase+=6.283185307179586*hz/rate;rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;float x=float(.2*(wave(phase,n<change?0:c.shape)+c.noise*(double(rng)/4294967295.*2-1)));if(n>=change&&n<change+gap)x=0;p.pitchFrameBuffer[p.pitchWriteIndex]=x;p.pitchWriteIndex=(p.pitchWriteIndex+1)%2048;if(n%256==255){p.lastPitchFrame=p.analyseCurrentPitchFrame();auto f=p.lastPitchFrame;double err=f.voiced?fabs(1200*log2(f.frequencyHz/hz)):1e6;if(c.glitch&&n>=change&&f.voiced&&fabs(1200*log2(f.frequencyHz/c.a))>600)++glitches;if(n>=deadline){++count;voiced+=f.voiced;correct+=err<=50;worst=std::max(worst,err);}}}
 bool ok=correct>=count*(c.noise>0?.95:1.0);passed+=ok;printf("%s rate=%.0f case=%s correct=%d/%d voiced=%d worst=%.3f glitch=%d\n",ok?"PASS":"FAIL",rate,c.name,correct,count,voiced,worst,glitches);}
 printf("TOTAL %d/%d\n",passed,total);return passed==total?0:1;}
'''
s=root.joinpath('plugins/auto-pitch/src/PluginProcessor.cpp').read_text()
start=s.index('SattariAutoPitchAudioProcessor::PitchFrame SattariAutoPitchAudioProcessor::analyseCurrentPitchFrame()');end=s.index('\ndouble SattariAutoPitchAudioProcessor::currentReferenceHz()',start)
for name,fn in [('r5',(out/'r5-exact-function.txt').read_text()),('candidate',s[start:end])]:
 (out/f'{name}-exact-function.txt').write_text(fn)
 cpp=out/f'{name}-probe.cpp';cpp.write_text(prefix.replace('QUALIFIER','const' if ') const' in fn.split('{')[0] else '')+fn+main)
 print(name,hashlib.sha256(fn.encode()).hexdigest())
 subprocess.run(['c++','-O3','-std=c++17','-I'+str(root/'core/include'),str(cpp),'-o',str(out/f'{name}-probe')],check=True)
