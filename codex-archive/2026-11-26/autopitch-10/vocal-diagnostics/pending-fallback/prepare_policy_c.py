from pathlib import Path
import json,hashlib,datetime,difflib
b=Path(__file__).resolve().parent;out=b/'supported_fold';folder=out/'sattari_audio_core';folder.mkdir(parents=True,exist_ok=True)
assert not (b/'policy-c-plan.json').exists()
original=(b/'baseline.h').read_text();s=(b/'supported_first/sattari_audio_core/SattariLivePitchEngine.h').read_text()
a=s.index('                    else\n                    {\n                        // An unconfirmed period');z=s.index('                }\n                else\n',a)
s=s[:a]+'''                    else
                    {
                        // During confirmation, the octave-folded alternative is
                        // publishable only if that actual period has a valid
                        // local dip passing the existing hold-confidence gate.
                        // It may be weaker than the raw candidate: the unchanged
                        // confirmation clock resolves that competing hypothesis.
                        int supportedFoldLag = -1;
                        double supportedFoldCost = 1.0;
                        if (hz >= minHz && hz <= maxHz && priorLag >= minLag && priorLag <= lagLimit)
                            for (int i = std::max (minLag, priorLag - 1);
                                 i <= std::min (lagLimit, priorLag + 1); ++i)
                            {
                                if (yin[(size_t) i] > yin[(size_t) (i - 1)]
                                    || (i < lagLimit && yin[(size_t) i] > yin[(size_t) (i + 1)]))
                                    continue;
                                const double cost = interpolatedDipCost (i, lagLimit);
                                if (1.0f - yin[(size_t) i] >= required && cost < supportedFoldCost)
                                {
                                    supportedFoldLag = i;
                                    supportedFoldCost = cost;
                                }
                            }
                        if (supportedFoldLag >= minLag)
                            confidence = std::clamp (1.0f - yin[(size_t) supportedFoldLag], 0.0f, 1.0f);
                        else
                        {
                            // A continuity transform must not manufacture an
                            // unsupported intermediate pitch such as 2F0/3.
                            hz = latest.frequencyHz;
                            if (firstCandidateHz >= latest.frequencyHz * 0.617
                                && firstCandidateHz <= latest.frequencyHz * 1.62)
                            {
                                hz = firstCandidateHz;
                                confidence = firstCandidateConfidence;
                            }
                        }
                    }
'''+s[z:]
(folder/'SattariLivePitchEngine.h').write_text(s)
(b/'supported_fold.patch').write_text(''.join(difflib.unified_diff(original.splitlines(True),s.splitlines(True),fromfile='a/core/include/sattari_audio_core/SattariLivePitchEngine.h',tofile='b/core/include/sattari_audio_core/SattariLivePitchEngine.h')))
plan={'registered_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'policy':'supported_fold','version':'C, explicitly designed after A/B introduced noisy-gliss causal-bound failures. Previous files/results preserved.','scope':'Scratch-only general publication rule. No detector/evidence/confirmation thresholds changed and no corpus tuning.','rule':'While confirmation remains pending, preserve the existing folded estimate only when its actual period neighborhood contains a bounded local minimum passing the existing confidence gate. Publish that support confidence. Otherwise use accepted first YIN candidate within the unchanged continuity band, else previous estimate. Completed release and stronger-prior rejection are unchanged.','relative_evidence':'Observed noisy-gliss folded periods are strongly voiced local minima but about0.018–0.028 higher cost than raw octave candidates, outside the existing10% comparison margin. C does not call them equivalent; it permits a currently supported alternative only for the existing bounded confirmation interval. Unsupported2F0/3 candidates have no local minimum/usable confidence.','header_sha256':hashlib.sha256(s.encode()).hexdigest(),'tests':'Unchanged289,1404,576 and actual-engine diagnostic on both architectures; preserve every failure and transition delay. No corpus run until assessment/authorization.','source_headers':'FrozenR6 f683c2f, not shared production mutation.'}
(b/'policy-c-plan.json').write_text(json.dumps(plan,indent=2)+'\n');print(json.dumps(plan,indent=2))
