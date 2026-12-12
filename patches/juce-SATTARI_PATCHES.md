# Local changes

## Signed VST3 project time for tuning plugins (2026-12-04)

`juce_audio_plugin_client_VST3.cpp` preserves the signed
`ProcessContext::projectTimeSamples` when the wrapper target defines
`SATTARI_VST3_SIGNED_PROJECT_TIME=1`. Auto Pitch and POLY opt in on their VST3
targets. The existing behavior remains the default for other targets.

Ardour 9.11 supplies continuous negative timestamps while feeding audio ahead
for latency compensation. Clamping those timestamps to zero made the tuning
scheduler interpret successive pre-roll blocks as seeks, resetting its delay
history. Host bypass and Correction Off consequently lost the opening audio
when exporting from the beginning of the timeline. Preserving signed time keeps
pre-roll continuous without weakening the processor's genuine-seek resets.

The direct VST3 timeline probe compares the same host-bypassed input on zero and
negative timelines, requiring exact delayed-dry output and unchanged reported
latency. The pre-fix signed candidate fails the negative-timeline cases for both
products while its positive controls pass. Actual DAW pre-roll, export and
save/reopen tests remain separate qualification gates.

## Signed AUv2 sample-time rounding for tuning plugins (2026-12-04)

`juce_audio_plugin_client_AU_1.mm` uses signed nearest-integer rounding when the
AU target defines `SATTARI_AU_SIGNED_PROJECT_TIME=1`. Auto Pitch and POLY opt in
on their AU targets; other targets retain the existing behavior. This applies to
both the host transport callback and render-timestamp fallback.

Adding 0.5 and then truncating advances negative integer sample positions by one
sample. At zero the offset disappears, creating a false seek and clearing the
processor's buffered audio. The direct AU timeline probe reproduces the lost
audio in both products and architectures while positive-timeline and genuine
seek controls pass. The correction retains negative sample positions and
positive rounding behavior, without changing the scheduler's reset policy.
The fallback regression explicitly uses offline mode because the fallback does
not supply a playing flag. AUv3 is not built by these candidate targets.
