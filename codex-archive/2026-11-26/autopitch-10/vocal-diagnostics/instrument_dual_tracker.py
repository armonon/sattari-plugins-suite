from pathlib import Path
import subprocess,hashlib,json
base=Path(__file__).resolve().parent
repo=base.parents[2]/'work/autopitch-recovery/source'
record={}
for revision in ['r5','r6']:
    original=(base/'r5-include/sattari_audio_core/SattariLivePitchEngine.h').read_text() if revision=='r5' else subprocess.check_output(['git','show','f683c2f:core/include/sattari_audio_core/SattariLivePitchEngine.h'],cwd=repo,text=True)
    h=original
    def replace(a,b):
        global h
        assert h.count(a)==1,(revision,a[:80],h.count(a))
        h=h.replace(a,b,1)
    replace('private:\n    void analyseFrame() noexcept\n    {','''private:
    struct Diagnostic {
        int serial=0,firstBest=-1,chosenBest=-1,pendingBefore=0,pendingAfter=0;
        double previousHz=0,firstLag=0,firstCost=0,rawHz=0,rawCost=0,foldedHz=0,priorCost=-1,preMedianHz=0,finalHz=0;
        bool priorStronger=false,released=false;
    } diagnostic;
    int diagnosticSerial=0;
    void analyseFrame() noexcept
    {
        diagnostic={}; diagnostic.serial=++diagnosticSerial; diagnostic.previousHz=latest.frequencyHz;
''' + ('        diagnostic.pendingBefore=pendingRawSamples;\n' if revision=='r6' else ''))
    replace('        // Entry remains stricter than hold so breaths cannot chatter the voiced','        diagnostic.firstBest=best;\n        // Entry remains stricter than hold so breaths cannot chatter the voiced')
    if revision=='r6':
        replace('        double lag = interpolatedLag (best, lagLimit);','        double lag = interpolatedLag (best, lagLimit);\n        diagnostic.firstLag=lag; diagnostic.firstCost=interpolatedDipCost(best,lagLimit);')
        replace('                        hz = rawHz;','                        diagnostic.released=true;\n                        hz = rawHz;')
        replace('                if (! priorHasStrongerEvidence)','                diagnostic.priorCost=priorCost; diagnostic.priorStronger=priorHasStrongerEvidence;\n                if (! priorHasStrongerEvidence)')
        replace('            if (hz != rawHz)','            diagnostic.foldedHz=hz;\n            if (hz != rawHz)')
        replace('        hz = std::clamp (hz, minHz, maxHz);','        diagnostic.pendingAfter=pendingRawSamples;\n        hz = std::clamp (hz, minHz, maxHz);')
    replace('        double hz = analysisSr / lag;','        double hz = analysisSr / lag;\n        diagnostic.chosenBest=best; diagnostic.rawHz=hz; diagnostic.rawCost=yin[(size_t)best];' + ('\n        diagnostic.firstLag=lag; diagnostic.firstCost=yin[(size_t)best];' if revision=='r5' else ''))
    replace('        recentHz[(size_t) medianWrite] = hz;','        diagnostic.preMedianHz=hz;\n        recentHz[(size_t) medianWrite] = hz;')
    replace('        latest.frequencyHz = hz;','        diagnostic.finalHz=hz;\n        latest.frequencyHz = hz;')
    folder=base/('instrumented-'+revision)/'sattari_audio_core';folder.mkdir(parents=True,exist_ok=True)
    (folder/'SattariLivePitchEngine.h').write_text(h)
    record[revision]={'original_sha256':hashlib.sha256(original.encode()).hexdigest(),'instrumented_sha256':hashlib.sha256(h.encode()).hexdigest()}
src=(base/'dual_tracker_fixed.cpp').read_text()
fields=['serial','previousHz','firstBest','firstLag','firstCost','chosenBest','rawHz','rawCost','foldedHz','priorCost','priorStronger','pendingBefore','pendingAfter','released','preMedianHz','finalHz']
src=src.replace('published_voiced\\n','published_voiced,'+','.join('diag_'+x for x in fields)+'\\n')
src=src.replace("<<published.frequencyHz<<','<<published.confidence<<','<<published.voiced<<'\\n';", "<<published.frequencyHz<<','<<published.confidence<<','<<published.voiced"+''.join("<<','<<engine.fastTracker.diagnostic."+x for x in fields)+"<<'\\n';")
(base/'dual_tracker_instrumented.cpp').write_text(src)
(base/'dual-tracker-instrumentation.json').write_text(json.dumps(record,indent=2)+'\n')
print(json.dumps(record,indent=2))
