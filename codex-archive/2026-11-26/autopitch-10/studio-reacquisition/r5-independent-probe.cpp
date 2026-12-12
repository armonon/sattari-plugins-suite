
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
 double currentReferenceHz()const{return 440.;}
 static double midiFromHz(double hz,double ref){return 69.+12.*std::log2(hz/ref);}
 PitchFrame analyseCurrentPitchFrame() const;
 void reset(){std::fill(pitchFrameBuffer.begin(),pitchFrameBuffer.end(),0.f);pitchWriteIndex=0;lastPitchFrame={};resetStudioPitchContinuity();}
};
SattariAutoPitchAudioProcessor::PitchFrame SattariAutoPitchAudioProcessor::analyseCurrentPitchFrame() const
{
    PitchFrame result;
    if (currentSampleRate <= 0.0 || pitchFrameBuffer.empty())
        return result;

    // YIN works on the raw (unwindowed) frame - the difference function already
    // handles edge effects, and windowing would bias d(tau) at larger lags.
    std::array<float, pitchFrameSize> frame {};
    double rms = 0.0;
    for (int i = 0; i < pitchFrameSize; ++i)
    {
        const int index = (pitchWriteIndex + i) % pitchFrameSize;
        const float sample = pitchFrameBuffer[(size_t) index];
        frame[(size_t) i] = sample;
        rms += (double) sample * (double) sample;
    }

    rms = std::sqrt (rms / (double) pitchFrameSize);
    result.rms = rms;
    if (rms < silenceRms)
        return result;

    // Source-aware pitch tracking range. Voice ranges keep the vocal-tuned
    // [70..950 Hz] window; instrument ranges widen low (40 Hz for bass) or
    // high (2 kHz for whistles / brass tops). The shapes are conservative —
    // wider than typical fundamentals so vibrato + bends stay inside.
    double rangeMinHz = minVoiceHz, rangeMaxHz = maxVoiceHz;
    voicedRangeHzForSource (rangeMinHz, rangeMaxHz);
    const int minLag = juce::jlimit (1, pitchFrameSize - 2, (int) std::floor (currentSampleRate / rangeMaxHz));
    const int maxLag = juce::jlimit (minLag + 1, pitchFrameSize - 2, (int) std::ceil (currentSampleRate / rangeMinHz));

    // --- YIN step 1+2: difference function and cumulative-mean normalisation ---
    std::array<double, pitchFrameSize> dprime {};
    dprime[0] = 1.0;
    double runningSum = 0.0;
    for (int tau = 1; tau <= maxLag; ++tau)
    {
        const int limit = pitchFrameSize - tau;
        const double d = sattari::dsp::yinSquaredDifference (
            frame.data(), frame.data() + tau, limit);
        runningSum += d;
        // CMNDF: d'(tau) = d(tau) / ((1/tau) * sum_{j=1..tau} d(j)).
        dprime[(size_t) tau] = (runningSum > 0.0) ? (d * (double) tau / runningSum) : 1.0;
    }

    // --- YIN step 3: absolute threshold (shortest period below threshold) -------
    // Classic YIN: walk tau upward and take the FIRST dip below the threshold,
    // stepping to its local minimum. Taking the shortest qualifying period is
    // what defeats sub-harmonic / octave-down errors by construction - a longer
    // (deeper) dip at 2T/3T never wins over the true fundamental at T.
    constexpr double yinThreshold = 0.15;      // classic YIN absolute threshold
    const double prevHz = lastPitchFrame.voiced ? lastPitchFrame.frequencyHz : 0.0;

    int chosenTau = -1;
    for (int tau = minLag; tau < maxLag; ++tau)
    {
        if (dprime[(size_t) tau] < yinThreshold)
        {
            // Step forward to the bottom of this dip.
            while (tau + 1 < maxLag && dprime[(size_t) (tau + 1)] < dprime[(size_t) tau])
                ++tau;
            chosenTau = tau;
            break;
        }
    }

    // No dip cleared the threshold: fall back to the global CMNDF minimum (lower
    // confidence, but still the best periodic guess for weakly-pitched frames).
    if (chosenTau < 0)
    {
        double mn = 1.0e18;
        for (int tau = minLag; tau <= maxLag; ++tau)
            if (dprime[(size_t) tau] < mn) { mn = dprime[(size_t) tau]; chosenTau = tau; }
    }
    if (chosenTau < minLag) chosenTau = minLag;

    // Continuity prior (online stand-in for pYIN's HMM transition smoothing):
    // if there is an EQUALLY-VALID shorter-period candidate near the previous
    // pitch, prefer it. This only ever pulls toward the previous octave when the
    // CMNDF there is also below threshold, so it smooths octave flicker without
    // forcing a wrong octave. (No effect on the very first voiced frame.)
    if (prevHz > 0.0)
    {
        const int prevTau = (int) std::lround (currentSampleRate / prevHz);
        for (int k = 2; k <= 4; ++k)
        {
            const int shorter = chosenTau / k;           // candidate higher octave
            if (shorter < minLag) break;
            if (std::abs (shorter - prevTau) <= 2
                && dprime[(size_t) shorter] < yinThreshold * 1.5)
            {
                chosenTau = shorter;
                break;
            }
        }
        // Mirror the test above for octave-UP mistakes. A strong upper harmonic
        // can make YIN choose T/2 even though the equally-periodic T candidate is
        // the one continuous with the previous frame. The old one-sided guard
        // fixed octave-down flicker only, leaving upward jumps to drive the pitch
        // shifter into a brief metallic chirp.
        for (int k = 2; k <= 4; ++k)
        {
            const int longer = chosenTau * k;
            if (longer > maxLag) break;
            if (std::abs (longer - prevTau) <= 2
                && dprime[(size_t) longer] < yinThreshold * 1.5)
            {
                chosenTau = longer;
                break;
            }
        }
    }

    // --- YIN step 4: parabolic interpolation on d' around the chosen tau --------
    double refinedTau = chosenTau;
    if (chosenTau > minLag && chosenTau < maxLag)
    {
        const double s0 = dprime[(size_t) (chosenTau - 1)];
        const double s1 = dprime[(size_t) chosenTau];
        const double s2 = dprime[(size_t) (chosenTau + 1)];
        const double denom = s0 - 2.0 * s1 + s2;
        if (std::abs (denom) > 1.0e-12)
            refinedTau += 0.5 * (s0 - s2) / denom;
    }

    // Confidence is periodicity = 1 - aperiodicity (the CMNDF value at the dip).
    const double periodicity = juce::jlimit (0.0, 1.0, 1.0 - dprime[(size_t) chosenTau]);
    if (periodicity < minConfidence)
    {
        result.confidence = periodicity;
        return result;
    }

    const double frequencyHz = currentSampleRate / refinedTau;
    result.frequencyHz = frequencyHz;
    result.midi = midiFromHz (frequencyHz, currentReferenceHz());
    result.confidence = periodicity;
    result.voiced = frequencyHz >= rangeMinHz && frequencyHz <= rangeMaxHz;
    return result;
}

struct Case{const char*name;double a,b;int shape;double noise;bool gap=false,reset=false,glitch=false;};
double wave(double p,int s){if(s==1)return.65*sin(p)+.25*sin(2*p)+.1*sin(3*p);if(s==2)return.7*sin(2*p)+.3*sin(3*p);if(s==3)return.1*sin(p)+.9*sin(2*p);return sin(p);}
int variant0(){int passed=0,total=0;
 const Case cases[]={{"up",173.0,346.0,0,0},{"down",346.0,173.0,0,0},{"major7",173.0,308.254545,0,0},{"fifth",173.0,259.5,0,0},{"up-rich",173.0,346.0,1,0},{"down-rich",346.0,173.0,1,0},{"up-missing",173.0,346.0,2,0},{"down-missing",346.0,173.0,2,0},{"up-second",173.0,346.0,3,0},{"down-second",346.0,173.0,3,0},{"stationary-second",173.0,173.0,3,0},{"stationary-missing",173.0,173.0,2,0},{"stationary-noise012",173.0,173.0,1,.12},{"stationary-noise035",173.0,173.0,1,.35},{"stationary-noise060",173.0,173.0,1,.60},{"up-noise035",173.0,346.0,1,.35},{"down-noise035",346.0,173.0,1,.35},{"silence",173.0,346.0,0,0,true},{"reset",173.0,346.0,0,0,false,true},{"glitch",173.0,346.0,0,0,false,false,true},{"lowedge",100,200,1,0},{"highedge",420,840,1,0}};
 for(double rate:{44100.,48000.,96000.})for(auto c:cases){++total;SattariAutoPitchAudioProcessor p;p.currentSampleRate=rate;double phase=0.41,worst=0;int voiced=0,correct=0,count=0,glitches=0;unsigned rng=0xabcdef01;const int change=int(.3*rate),gap=c.gap?int(.1*rate):0,deadline=change+gap+4096+768,end=deadline+int(.22*rate);
 for(int n=0;n<end;++n){if(c.reset&&n==change)p.reset();double hz=n<change?c.a:c.b;if(c.glitch&&n>=change+512)hz=c.a;phase+=6.283185307179586*hz/rate;rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;float x=float(.2*(wave(phase,n<change?0:c.shape)+c.noise*(double(rng)/4294967295.*2-1)));if(n>=change&&n<change+gap)x=0;p.pitchFrameBuffer[p.pitchWriteIndex]=x;p.pitchWriteIndex=(p.pitchWriteIndex+1)%2048;if(n%256==255){p.lastPitchFrame=p.analyseCurrentPitchFrame();auto f=p.lastPitchFrame;double err=f.voiced?fabs(1200*log2(f.frequencyHz/hz)):1e6;if(c.glitch&&n>=change&&f.voiced&&fabs(1200*log2(f.frequencyHz/c.a))>600)++glitches;if(n>=deadline){++count;voiced+=f.voiced;correct+=err<=50;worst=std::max(worst,err);}}}
 bool ok=correct>=count*(c.noise>0?.95:1.0);passed+=ok;printf("%s rate=%.0f case=%s correct=%d/%d voiced=%d worst=%.3f glitch=%d\n",ok?"PASS":"FAIL",rate,c.name,correct,count,voiced,worst,glitches);}
 printf("TOTAL %d/%d\n",passed,total);return passed==total?0:1;}

int variant1(){int passed=0,total=0;
 const Case cases[]={{"up",277.0,554.0,0,0},{"down",554.0,277.0,0,0},{"major7",277.0,493.563636,0,0},{"fifth",277.0,415.5,0,0},{"up-rich",277.0,554.0,1,0},{"down-rich",554.0,277.0,1,0},{"up-missing",277.0,554.0,2,0},{"down-missing",554.0,277.0,2,0},{"up-second",277.0,554.0,3,0},{"down-second",554.0,277.0,3,0},{"stationary-second",277.0,277.0,3,0},{"stationary-missing",277.0,277.0,2,0},{"stationary-noise012",277.0,277.0,1,.12},{"stationary-noise035",277.0,277.0,1,.35},{"stationary-noise060",277.0,277.0,1,.60},{"up-noise035",277.0,554.0,1,.35},{"down-noise035",554.0,277.0,1,.35},{"silence",277.0,554.0,0,0,true},{"reset",277.0,554.0,0,0,false,true},{"glitch",277.0,554.0,0,0,false,false,true},{"lowedge",100,200,1,0},{"highedge",420,840,1,0}};
 for(double rate:{44100.,48000.,96000.})for(auto c:cases){++total;SattariAutoPitchAudioProcessor p;p.currentSampleRate=rate;double phase=0.78,worst=0;int voiced=0,correct=0,count=0,glitches=0;unsigned rng=0x1765423;const int change=int(.3*rate),gap=c.gap?int(.1*rate):0,deadline=change+gap+4096+768,end=deadline+int(.22*rate);
 for(int n=0;n<end;++n){if(c.reset&&n==change)p.reset();double hz=n<change?c.a:c.b;if(c.glitch&&n>=change+512)hz=c.a;phase+=6.283185307179586*hz/rate;rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;float x=float(.2*(wave(phase,n<change?0:c.shape)+c.noise*(double(rng)/4294967295.*2-1)));if(n>=change&&n<change+gap)x=0;p.pitchFrameBuffer[p.pitchWriteIndex]=x;p.pitchWriteIndex=(p.pitchWriteIndex+1)%2048;if(n%256==255){p.lastPitchFrame=p.analyseCurrentPitchFrame();auto f=p.lastPitchFrame;double err=f.voiced?fabs(1200*log2(f.frequencyHz/hz)):1e6;if(c.glitch&&n>=change&&f.voiced&&fabs(1200*log2(f.frequencyHz/c.a))>600)++glitches;if(n>=deadline){++count;voiced+=f.voiced;correct+=err<=50;worst=std::max(worst,err);}}}
 bool ok=correct>=count*(c.noise>0?.95:1.0);passed+=ok;printf("%s rate=%.0f case=%s correct=%d/%d voiced=%d worst=%.3f glitch=%d\n",ok?"PASS":"FAIL",rate,c.name,correct,count,voiced,worst,glitches);}
 printf("TOTAL %d/%d\n",passed,total);return passed==total?0:1;}

int variant2(){int passed=0,total=0;
 const Case cases[]={{"up",311.0,622.0,0,0},{"down",622.0,311.0,0,0},{"major7",311.0,554.145455,0,0},{"fifth",311.0,466.5,0,0},{"up-rich",311.0,622.0,1,0},{"down-rich",622.0,311.0,1,0},{"up-missing",311.0,622.0,2,0},{"down-missing",622.0,311.0,2,0},{"up-second",311.0,622.0,3,0},{"down-second",622.0,311.0,3,0},{"stationary-second",311.0,311.0,3,0},{"stationary-missing",311.0,311.0,2,0},{"stationary-noise012",311.0,311.0,1,.12},{"stationary-noise035",311.0,311.0,1,.35},{"stationary-noise060",311.0,311.0,1,.60},{"up-noise035",311.0,622.0,1,.35},{"down-noise035",622.0,311.0,1,.35},{"silence",311.0,622.0,0,0,true},{"reset",311.0,622.0,0,0,false,true},{"glitch",311.0,622.0,0,0,false,false,true},{"lowedge",100,200,1,0},{"highedge",420,840,1,0}};
 for(double rate:{44100.,48000.,96000.})for(auto c:cases){++total;SattariAutoPitchAudioProcessor p;p.currentSampleRate=rate;double phase=1.15,worst=0;int voiced=0,correct=0,count=0,glitches=0;unsigned rng=0x7fffffff;const int change=int(.3*rate),gap=c.gap?int(.1*rate):0,deadline=change+gap+4096+768,end=deadline+int(.22*rate);
 for(int n=0;n<end;++n){if(c.reset&&n==change)p.reset();double hz=n<change?c.a:c.b;if(c.glitch&&n>=change+512)hz=c.a;phase+=6.283185307179586*hz/rate;rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;float x=float(.2*(wave(phase,n<change?0:c.shape)+c.noise*(double(rng)/4294967295.*2-1)));if(n>=change&&n<change+gap)x=0;p.pitchFrameBuffer[p.pitchWriteIndex]=x;p.pitchWriteIndex=(p.pitchWriteIndex+1)%2048;if(n%256==255){p.lastPitchFrame=p.analyseCurrentPitchFrame();auto f=p.lastPitchFrame;double err=f.voiced?fabs(1200*log2(f.frequencyHz/hz)):1e6;if(c.glitch&&n>=change&&f.voiced&&fabs(1200*log2(f.frequencyHz/c.a))>600)++glitches;if(n>=deadline){++count;voiced+=f.voiced;correct+=err<=50;worst=std::max(worst,err);}}}
 bool ok=correct>=count*(c.noise>0?.95:1.0);passed+=ok;printf("%s rate=%.0f case=%s correct=%d/%d voiced=%d worst=%.3f glitch=%d\n",ok?"PASS":"FAIL",rate,c.name,correct,count,voiced,worst,glitches);}
 printf("TOTAL %d/%d\n",passed,total);return passed==total?0:1;}

int variant3(){int passed=0,total=0;
 const Case cases[]={{"up",389.0,778.0,0,0},{"down",778.0,389.0,0,0},{"major7",389.0,693.127273,0,0},{"fifth",389.0,583.5,0,0},{"up-rich",389.0,778.0,1,0},{"down-rich",778.0,389.0,1,0},{"up-missing",389.0,778.0,2,0},{"down-missing",778.0,389.0,2,0},{"up-second",389.0,778.0,3,0},{"down-second",778.0,389.0,3,0},{"stationary-second",389.0,389.0,3,0},{"stationary-missing",389.0,389.0,2,0},{"stationary-noise012",389.0,389.0,1,.12},{"stationary-noise035",389.0,389.0,1,.35},{"stationary-noise060",389.0,389.0,1,.60},{"up-noise035",389.0,778.0,1,.35},{"down-noise035",778.0,389.0,1,.35},{"silence",389.0,778.0,0,0,true},{"reset",389.0,778.0,0,0,false,true},{"glitch",389.0,778.0,0,0,false,false,true},{"lowedge",100,200,1,0},{"highedge",420,840,1,0}};
 for(double rate:{44100.,48000.,96000.})for(auto c:cases){++total;SattariAutoPitchAudioProcessor p;p.currentSampleRate=rate;double phase=1.5199999999999998,worst=0;int voiced=0,correct=0,count=0,glitches=0;unsigned rng=0x31415926;const int change=int(.3*rate),gap=c.gap?int(.1*rate):0,deadline=change+gap+4096+768,end=deadline+int(.22*rate);
 for(int n=0;n<end;++n){if(c.reset&&n==change)p.reset();double hz=n<change?c.a:c.b;if(c.glitch&&n>=change+512)hz=c.a;phase+=6.283185307179586*hz/rate;rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;float x=float(.2*(wave(phase,n<change?0:c.shape)+c.noise*(double(rng)/4294967295.*2-1)));if(n>=change&&n<change+gap)x=0;p.pitchFrameBuffer[p.pitchWriteIndex]=x;p.pitchWriteIndex=(p.pitchWriteIndex+1)%2048;if(n%256==255){p.lastPitchFrame=p.analyseCurrentPitchFrame();auto f=p.lastPitchFrame;double err=f.voiced?fabs(1200*log2(f.frequencyHz/hz)):1e6;if(c.glitch&&n>=change&&f.voiced&&fabs(1200*log2(f.frequencyHz/c.a))>600)++glitches;if(n>=deadline){++count;voiced+=f.voiced;correct+=err<=50;worst=std::max(worst,err);}}}
 bool ok=correct>=count*(c.noise>0?.95:1.0);passed+=ok;printf("%s rate=%.0f case=%s correct=%d/%d voiced=%d worst=%.3f glitch=%d\n",ok?"PASS":"FAIL",rate,c.name,correct,count,voiced,worst,glitches);}
 printf("TOTAL %d/%d\n",passed,total);return passed==total?0:1;}

int main(){return variant0()+variant1()+variant2()+variant3();}
