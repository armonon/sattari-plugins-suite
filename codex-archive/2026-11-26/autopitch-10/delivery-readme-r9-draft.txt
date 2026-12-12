AUTO PITCH R9 — RECOVERED AND REPAIRED CANDIDATE
Draft delivery notes. Final qualification status belongs in the dated review.

Source commit: b2fc838797c05e42b11cc6bf9c7c6e203228bba2
Candidate manifest SHA256: ef6d178a2a5481f1079182a5d8dbc0fc034f5259fac6971d9b157e9830a822b1
AU executable SHA256: 8f7b186fdcfb6e822b7210007159dd7e150be918ad47d5bbef33fd130921b6c5
VST3 executable SHA256: 2c577b4d8776d853060fdee71ca0ab6faa7bfa89fae01b0fcfae271492e9d410

WHAT THIS IS
This is the repaired reconstruction recovered from the strongest available source lineage. It is not a claim to have recovered the exact original October 18 source tree. The source archive contains the complete tracked repaired checkout, including vendored build inputs, the CREPE model and the ONNX Runtime binary SDK.

The dated AutoPitch-Review.html distinguishes results on this exact candidate from historical evidence and unresolved work. Passing automated tests, including pluginval strictness10, is not a 10/10 sound-quality score. Historical documents inside the source tree retain their original dates and scope.

CONTENTS
AutoPitch-AU-VST3.zip: the exact universal arm64/x86_64 AU and VST3 bundles, bundled ONNX Runtime, candidate manifest and dependency notices.
AutoPitch-Source.tar.gz: the tracked source snapshot and RECOVERY_SOURCE_MANIFEST.json for source identity verification.
AutoPitch-Evidence.zip: selected original logs, inputs, harnesses and reports, with an exact file inventory.
AutoPitch-Review.html: repairs, validation results, limitations and remaining acceptance work.
delivery-manifest.json: hashes of the delivered files. Successful archive verification is separate from plugin qualification.

PLUGIN USE
Use the complete .component or .vst3 bundle, including its Frameworks folder. Do not copy the executable alone. The AU is in candidate-r9/bundles/AU/; the VST3 is in candidate-r9/bundles/VST3/.

Close the host before replacing its plugin bundle. Preserve the existing bundle as a backup. Standard per-user locations are ~/Library/Audio/Plug-Ins/Components/ and ~/Library/Audio/Plug-Ins/VST3/. Reopen the host and use its normal rescan if needed. Restore the preserved complete bundle to roll back.

These are locally built, ad-hoc signed bundles, not a notarized public installer. The deployment target is macOS13.3; actual tested OS and hardware are recorded in the review. Rosetta testing on Apple silicon is not physical Intel testing.

REBUILD
Extract AutoPitch-Source.tar.gz. From auto-pitch-source, run:
  bash scripts/build_autopitch_recovery.sh /absolute/path/to/a/new/build-directory 3
The script configures the universal Release AU/VST3, required bundled ONNX, RubberBand and qualification executables without installing plugins. It requires the Apple development toolchain, CMake and Ninja. Qualification scripts and exact recorded commands are supplied with the source/evidence.

The optimized Live YIN path is qualified for the recorded Apple Clang17 build and floating-point settings. Unsupported configurations detected by its compiler, architecture and build guards use the scalar fallback. Those guards cannot detect every custom floating-point flag. A rebuild with changed toolchain or flags needs fresh functional, audio and timing qualification; it does not inherit this binary's results.

LISTENING REVIEW
Use the separately supplied local listening packets for natural Studio correction, live Extreme correction and hard Studio tuning. The Ultra/Range packet is an additional known-regression diagnostic. Start each packet's supplied local server and use its documented stable port. Keep the same browser and port to retain local notes; export feedback JSON before closing. All audio is local. No automatic or simulated feedback is a human listening verdict.

The public vocadito reference labels describe sung fundamental frequency, not the intended corrected notes. Its detector metrics cannot substitute for listening, a private holdout corpus, actual device latency/dropout measurements or MainStage workflow checks.
