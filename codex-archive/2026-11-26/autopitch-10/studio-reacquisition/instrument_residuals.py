from pathlib import Path
import hashlib,json,datetime
b=Path(__file__).resolve().parent
p=b/'residual-diagnostic';p.mkdir(exist_ok=True)
s=(b/'independent-frozen-probe.cpp').read_text().split('struct Case{')[0]
base=s
s=s.replace(' double studioPendingPitchHz=0;int studioPendingPitchSamples=0;',''' struct Diagnostic {int firstTau=-1,candidateTau=-1,chosenBeforeConfirm=-1,finalTau=-1,pendingBefore=0,pendingAfter=0;double previousHz=0,firstLag=0,firstCost=0,candidateCost=0,priorCost=0,finalLag=0;bool released=false;} diagnostic;
 double studioPendingPitchHz=0;int studioPendingPitchSamples=0;''')
s=s.replace('    PitchFrame result;','    diagnostic={};diagnostic.pendingBefore=studioPendingPitchSamples;diagnostic.previousHz=lastPitchFrame.frequencyHz;\n    PitchFrame result;',1)
s=s.replace('    {\n        const double firstCost = dipCost (chosenTau), firstLag = refinedLag (chosenTau);','    diagnostic.firstTau=chosenTau;diagnostic.firstLag=refinedLag(chosenTau);diagnostic.firstCost=dipCost(chosenTau);\n    {\n        const double firstCost = dipCost (chosenTau), firstLag = refinedLag (chosenTau);',1)
s=s.replace('    const int candidateTau = chosenTau;','    const int candidateTau = chosenTau;\n    diagnostic.candidateTau=candidateTau;diagnostic.candidateCost=dipCost(candidateTau);',1)
s=s.replace('    // A valid period near the old note is not proof that the note continued:','    diagnostic.chosenBeforeConfirm=chosenTau;diagnostic.priorCost=dipCost(chosenTau);\n    // A valid period near the old note is not proof that the note continued:',1)
s=s.replace('            chosenTau = candidateTau;','            diagnostic.released=true;\n            chosenTau = candidateTau;',1)
s=s.replace('    const double refinedTau = refinedLag (chosenTau);','    const double refinedTau = refinedLag (chosenTau);\n    diagnostic.finalTau=chosenTau;diagnostic.finalLag=refinedTau;diagnostic.pendingAfter=studioPendingPitchSamples;',1)
main=r'''
#include <fstream>
#include <iomanip>
struct Case{const char*name;double a,b;int shape;double noise;};
double wave(double p,int s){if(s==1)return.65*sin(p)+.25*sin(2*p)+.1*sin(3*p);if(s==3)return.1*sin(p)+.9*sin(2*p);return sin(p);}
int main(int argc,char**argv){if(argc!=2)return2;std::ofstream csv(argv[1]);csv<<std::setprecision(17)<<"case,end_sample,scored,expected_hz,hz,confidence,voiced,previous_hz,first_tau,first_lag,first_cost,candidate_tau,candidate_cost,chosen_before_confirmation,prior_cost,final_tau,final_lag,pending_before,pending_after,released\n";
const Case cases[]={{"down-second",346,173,3,0},{"stationary-second",173,173,3,0},{"stationary-noise035",173,173,1,.35},{"down-noise035",346,173,1,.35}};
for(auto c:cases){constexpr double rate=96000;SattariAutoPitchAudioProcessor p;p.currentSampleRate=rate;double phase=.41,worst=0;int correct=0,count=0;unsigned rng=0xabcdef01;const int change=int(.3*rate),deadline=change+4096+768,end=deadline+int(.22*rate);
for(int n=0;n<end;++n){double hz=n<change?c.a:c.b;phase+=6.283185307179586*hz/rate;rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;float x=float(.2*(wave(phase,n<change?0:c.shape)+c.noise*(double(rng)/4294967295.*2-1)));p.pitchFrameBuffer[p.pitchWriteIndex]=x;p.pitchWriteIndex=(p.pitchWriteIndex+1)%2048;if(n%256==255){p.lastPitchFrame=p.analyseCurrentPitchFrame();auto f=p.lastPitchFrame;double err=f.voiced?fabs(1200*log2(f.frequencyHz/hz)):1e6;if(n>=deadline){++count;correct+=err<=50;worst=std::max(worst,err);}csv<<c.name<<','<<n+1<<','<<(n>=deadline)<<','<<hz<<','<<f.frequencyHz<<','<<f.confidence<<','<<f.voiced;
DIAGNOSTIC_OUTPUT
csv<<'\n';}}
printf("CASE %s correct=%d/%d worst=%.9f\n",c.name,correct,count,worst);}
return 0;}
'''.replace('return2','return 2')
fields=['previousHz','firstTau','firstLag','firstCost','candidateTau','candidateCost','chosenBeforeConfirm','priorCost','finalTau','finalLag','pendingBefore','pendingAfter','released']
(p/'instrumented.cpp').write_text(s+main.replace('DIAGNOSTIC_OUTPUT','csv'+''.join("<<','<<p.diagnostic."+k for k in fields)+';'))
(p/'baseline.cpp').write_text(base+main.replace('DIAGNOSTIC_OUTPUT',''))
(p/'plan.json').write_text(json.dumps({'scope':'Read-only exact frozen Studio function with field-only trace assignments. Four observed173Hz96k residuals; no production edits/threshold changes.','created_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'original_probe_sha256':hashlib.sha256((b/'independent-frozen-probe.cpp').read_bytes()).hexdigest(),'candidate_function_sha256':hashlib.sha256((b/'candidate-exact-function.txt').read_bytes()).hexdigest(),'generator':'Exact variant0 phase0.41 seed0xabcdef01, rate96000, four cases copied unchanged. Compare uninstrumented and instrumented original-output columns.'},indent=2)+'\n')
