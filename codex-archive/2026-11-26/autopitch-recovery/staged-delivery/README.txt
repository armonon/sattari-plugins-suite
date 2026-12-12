Sattari Auto Pitch — recovered internal candidate
2026-11-26

Source commit: 815bf2a5ed681387690f2d32a344b16ce5262e09
Universal AU and VST3 bundles include ONNX Runtime and notices.
The bundles have not been installed and use development signatures.

Known quality limits remain: Studio opposite-polarity cancellation residuals
and isolated Ultra/Range near-cancellation grain-placement bursts.
Quiet 96 kHz Transpose also exceeded callback CPU budgets at both 512 and
1024 frames; increasing the buffer did not establish a realtime workaround.
Strict failed probes and measured overruns are preserved in the evidence.
This is not a 10/10 release. DAW/device and listening acceptance remain open.

Read AutoPitch-Recovery-Report.html and AutoPitch-Recovery-Evidence.zip
for the repairs, completed tests, exact hashes and remaining limitations.
