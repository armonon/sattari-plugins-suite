from pathlib import Path
import subprocess,hashlib,json,datetime,difflib
base=Path(__file__).resolve().parent
repo=base.parents[2]/'work/autopitch-recovery/source'
out=base/'pending-fallback';out.mkdir(exist_ok=True)
original=subprocess.check_output(['git','show','f683c2f:core/include/sattari_audio_core/SattariLivePitchEngine.h'],cwd=repo,text=True)
contract=subprocess.check_output(['git','show','f683c2f:plugins/auto-pitch/tests/live_pitch_reacquisition_contract.cpp'],cwd=repo,text=True)
(out/'baseline.h').write_text(original)
(out/'development_contract.cpp').write_text(contract)
(out/'generalization.cpp').write_text((base/'reacquisition_generalization.cpp').read_text())
(out/'actual_engine_diagnostic.cpp').write_text((base/'dual_tracker_fixed.cpp').read_text())
record={'registered_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'scope':'Scratch-only policy comparison after diagnosing two observed heavy-noise generalization regressions. No new production changes, no public-corpus tuning, no claim this reused synthetic matrix is unseen. Run only after parent releases CPU window.','source_commit':'f683c2f','baseline_header_sha256':hashlib.sha256(original.encode()).hexdigest(),'policies':{},'gates':['Existing 289 development contracts unchanged, including analytical gliss timing, allocation checks, octave/fifth/strong-harmonic transitions and explicit inherited one-hop glitch allowance.','Existing 1404 registered synthetic cases unchanged; no threshold relaxation and all new failures reported.','Actual Extreme engine traces for the two observed96k regressions; compare full/fast/selected/published error, confidence and genuine transition delay across the full matrix.','No completed release timing, persistence tolerance, evidence margin, continuity band, YIN selection threshold or entry/hold gate changes.','No corpus execution until policy justification and parent authorization.']}
needle='''                        pendingRawSamples = 0;
                    }
                }
                else
'''
assert original.count(needle)==1
for name in ['hold_prior','supported_first']:
 h=original
 if name=='supported_first':
  lag='        double lag = interpolatedLag (best, lagLimit);'
  assert h.count(lag)==1
  h=h.replace(lag,lag+'\n        const double firstCandidateHz = analysisSr / lag;\n        const float firstCandidateConfidence = confidence;',1)
 fallback='''                    else
                    {
                        // An unconfirmed period must not manufacture an
                        // unsupported pitch through octave folding.
                        hz = latest.frequencyHz;
'''
 if name=='supported_first':
  fallback+='''                        // Keep the independently selected first YIN dip if it
                        // already lies within the existing continuity band.
                        if (firstCandidateHz >= latest.frequencyHz * 0.617
                            && firstCandidateHz <= latest.frequencyHz * 1.62)
                        {
                            hz = firstCandidateHz;
                            confidence = firstCandidateConfidence;
                        }
'''
 fallback+='                    }\n'
 h=h.replace(needle,needle.replace('                }\n                else\n',fallback+'                }\n                else\n'),1)
 folder=out/name/'sattari_audio_core';folder.mkdir(parents=True,exist_ok=True);(folder/'SattariLivePitchEngine.h').write_text(h)
 patch=''.join(difflib.unified_diff(original.splitlines(True),h.splitlines(True),fromfile='a/core/include/sattari_audio_core/SattariLivePitchEngine.h',tofile='b/core/include/sattari_audio_core/SattariLivePitchEngine.h'))
 (out/(name+'.patch')).write_text(patch)
 record['policies'][name]={'header_sha256':hashlib.sha256(h.encode()).hexdigest(),'description':'While evidence-approved candidate confirmation remains pending, hold the previous published estimate.'+(' Prefer the original pre-multiple YIN candidate only if within existing continuity band and its unchanged initial confidence gate; use that candidate confidence.' if name=='supported_first' else ' Existing periodicity-confidence reporting remains unchanged during hold; it is not a calibrated probability of the held fundamental.'),'no_new_state_or_thresholds':True}
(out/'plan.json').write_text(json.dumps(record,indent=2)+'\n')
print(json.dumps(record,indent=2))
