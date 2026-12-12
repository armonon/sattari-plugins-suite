from pathlib import Path
b=Path(__file__).resolve().parent;s=(b/'continuous_diagnostic.cpp').read_text();s=s.replace('for(double sr:{44100.,48000.,96000.})','for(double sr:{44100.,48000.})').replace('for(double f:{180.,250.})','for(double f:{180.})').replace('for(unsigned seed:{134046351u,2718281828u})','for(unsigned seed:{2718281828u})')
a=s.index('        const std::vector<Case> cases {');z=s.index('        for(const auto& c:cases)',a)
s=s[:a]+'''        const std::vector<Case> cases {{"gliss-rich-noise060",f,2*f,1,.60,false,false,false,true}};
'''+s[z:]
needle='            const int at=std::clamp('
pos=s.index(needle)
s=s[:pos]+'''            const auto& d=tracker.diagnostic;
            double actualFoldCost=1.;int actualFoldLag=-1;
            const int foldAt=d.foldedHz>0?(int)std::lround(tracker.analysisSr/d.foldedHz):-100;
            for(int i=std::max(tracker.minLag,foldAt-1);i<=std::min(tracker.maxLag,foldAt+1);++i)
                if(tracker.yin[(size_t)i]<=tracker.yin[(size_t)(i-1)] && (i==tracker.maxLag || tracker.yin[(size_t)i]<=tracker.yin[(size_t)(i+1)])) {
                    const double cost=tracker.interpolatedDipCost(i,tracker.maxLag);
                    if(cost<actualFoldCost){actualFoldCost=cost;actualFoldLag=i;}
                }
            std::printf("EVIDENCE rate=%.0f profile=%s at_ms=%.3f first_hz=%.9f first_cost=%.9f raw_hz=%.9f folded_hz=%.9f prior_cost=%.9f fold_min_lag=%d fold_min_cost=%.9f comparable=%d\\n",sr,profile.name,1000.*(n-change)/sr,tracker.analysisSr/d.firstLag,d.firstCost,d.rawHz,d.foldedHz,d.priorCost,actualFoldLag,actualFoldCost,(int)(actualFoldLag>=0&&actualFoldCost<=d.firstCost+tracker.periodicityEvidenceMargin(d.firstCost)));
'''+s[pos:]
(b/'gliss_evidence.cpp').write_text(s)
