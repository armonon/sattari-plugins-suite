from pathlib import Path
import json,hashlib,datetime
b=Path(__file__).resolve().parent
p=b/'continuous-plan.json'
assert not p.exists(),'Do not overwrite the registered diagnostic plan'
s=(b/'generalization.cpp').read_text()
s=s.replace('    return std::sin(phase);','    if (shape == 4) return .1*std::sin(phase)+.9*std::sin(3*phase);\n    if (shape == 5) return .1*std::sin(phase)+.9*std::sin(4*phase);\n    return std::sin(phase);',1)
s=s.replace('        if(n>=deadline && n%hop==0) {','''        if(n>=change && n%hop==0 && tracker.pendingRawSamples>0 && estimate.voiced) {
            const int at=std::clamp((int)std::lround(tracker.analysisSr/estimate.frequencyHz),tracker.minLag,tracker.maxLag);
            std::printf("PENDING rate=%.0f profile=%s case=%s frequency=%.6f seed=%u at_ms=%.3f input_hz=%.9f output_hz=%.9f confidence=%.9f current_output_support=%.9f candidate_hz=%.9f pending_samples=%d\\n",sr,profile.name,test.name,test.before,generalizationSeed,1000.*(n-change)/sr,f,estimate.frequencyHz,estimate.confidence,std::clamp(1.-tracker.yin[(size_t)at],0.,1.),tracker.pendingRawHz,tracker.pendingRawSamples);
        }
        if(n>=deadline && n%hop==0) {''',1)
start=s.index('    for(double sr:',s.index('int main()'))
s=s[:start]+'''    for(double sr:{44100.,48000.,96000.})for(const auto& p:profiles)for(double f:{180.,250.})for(unsigned seed:{134046351u,2718281828u}) {
        generalizationSeed=seed;
        std::printf("GENERALIZATION rate=%.0f profile=%s frequency=%.6f seed=%u\\n",sr,p.name,f,seed);
        const std::vector<Case> cases {
            {"up-dominant-third",f,2*f,4,0},{"down-dominant-third",2*f,f,4,0},
            {"up-dominant-fourth",f,2*f,5,0},{"down-dominant-fourth",2*f,f,5,0},
            {"vibrato-rich-noise035",f,f,1,.35,false,false,true},
            {"vibrato-rich-noise060",f,f,1,.60,false,false,true},
            {"vibrato-third-noise035",f,f,4,.35,false,false,true},
            {"vibrato-third-noise060",f,f,4,.60,false,false,true},
            {"vibrato-fourth-noise035",f,f,5,.35,false,false,true},
            {"vibrato-fourth-noise060",f,f,5,.60,false,false,true},
            {"gliss-rich-noise035",f,2*f,1,.35,false,false,false,true},
            {"gliss-rich-noise060",f,2*f,1,.60,false,false,false,true}
        };
        for(const auto& c:cases){++total;passed+=run(sr,p,c);}
    }
    std::printf("SUMMARY passed=%d total=%d\\n",passed,total);
    return passed==total?0:1;
}
'''
(b/'continuous_diagnostic.cpp').write_text(s)
f=b/'baseline'/'sattari_audio_core';f.mkdir(parents=True,exist_ok=True);(f/'SattariLivePitchEngine.h').write_text((b/'baseline.h').read_text())
plan={'registered_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'scope':'Additional scratch-only policy tradeoff diagnostic, chosen before its first run after existing A/B gates passed. Reuses source formulas and existing timing/error gates but new frequencies/seeds and dominant3rd/4th cases. Not a blind holdout; all failures will be retained. No retuning.','frequencies_hz':[180,250],'seeds':[134046351,2718281828],'rates':[44100,48000,96000],'profiles':['Range (also actual Extreme full)','Ultra','Extreme-long (additional diagnostic)','Extreme-fast'],'cases':12,'total':576,'policies':['baseline','hold_prior','supported_first'],'continuous_sources':'5Hz60cent vibrato; octave gliss over0.4s; rich or weak-fundamental/dominant3rd/4th; noise0.35/0.60. Noise is present before and after envelope transition.','gates':'Existing50c steady/gliss and100c vibrato accuracy;95% for noisy,100% clean, original separate causal gliss bound. No new exclusions.','confidence_diagnostic':'During pending confirmation, record published confidence and1-CMNDF at the nearest lag of actual emitted output. This is a local support diagnostic, not calibrated probability; median history can legitimately disagree with current-frame support.','source_sha256':hashlib.sha256(s.encode()).hexdigest()}
p.write_text(json.dumps(plan,indent=2)+'\n')
print(p)
