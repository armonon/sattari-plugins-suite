from pathlib import Path
r=Path('/Users/lillypad/Documents/Codex/2026-11-26/i-w/work/autopitch-recovery/source')
p=r/'plugins/auto-pitch/src/PluginProcessor.cpp'
s=p.read_text()
s=s.replace('    scheduledMidi.ensureSize (65536);\n    scheduledMidi.clear();','    scheduledMidi.ensureSize (65536);\n    scheduledEventMidi.ensureSize (65536);\n    scheduledMidi.clear();\n    scheduledEventMidi.clear();',1)
s=s.replace('    scheduledMidi.clear();\n    scheduledPosition.reset();','    scheduledMidi.clear();\n    scheduledEventMidi.clear();\n    scheduledPosition.reset();',1)
a=s.index('SattariAutoPitchAudioProcessor::PitchFrame SattariAutoPitchAudioProcessor::buildCorrectionFrame')
b=s.index('\nvoid SattariAutoPitchAudioProcessor::applyTargetHysteresis',a)
old=s[a:b]
start=old.index('    int targetMidi = nearestScaleMidi')
end=old.index('    detected.targetMidi')
select=old[start:end]
select=select.replace('nearestScaleMidi (detected.midi, rootIndex, scaleName)','nearestScaleMidi (sourceMidi, origin.root, scaleName)').replace('((m - rootIndex)', '((m - origin.root)')
select=select.replace('    const int mask = juce::jlimit (0, 4095, (int) apvts.getRawParameterValue ("enabledNotes")->load());\n','')
new='''int SattariAutoPitchAudioProcessor::correctionTargetForMidi (double sourceMidi,
                                                             const KeyOrigin& origin,
                                                             int mask) const
{
    const auto scaleName = scaleChoices[juce::jlimit (0, scaleChoices.size() - 1, origin.scale)];
'''+select+'''    return targetMidi;
}

SattariAutoPitchAudioProcessor::PitchFrame SattariAutoPitchAudioProcessor::buildCorrectionFrame (PitchFrame detected) const
{
    if (! detected.voiced)
        return detected;

    // One coherent decision, shared with explicit Live MIDI targets.
    const auto origin = currentKeyOrigin();
    const int rootIndex = origin.root;
    const int scaleIndex = origin.scale;
    const int mask = juce::jlimit (0, 4095, (int) apvts.getRawParameterValue ("enabledNotes")->load());
    const int targetMidi = correctionTargetForMidi (detected.midi, origin, mask);
'''+old[end:]
s=s[:a]+new+s[b:]
s=s.replace('''            processBlockCore (scheduledInput, scheduledMidi);
            readBypassDelayed (scheduledDry, processingQuantum);''','''            processScheduledQuantum();''',1)
pos=s.index('\nvoid SattariAutoPitchAudioProcessor::processBlockCore')
s=s[:pos]+'''
void SattariAutoPitchAudioProcessor::processScheduledQuantum()
{
    // Do not apply the last event in a quantum to samples which preceded it.
    // Keep the persistent outer grid, but dispatch each MIDI boundary in source
    // time. Both wet and bypass references must use the same subrange. Storage is
    // reserved in prepareToPlay, so normal note/CC traffic does not allocate here.
    const auto quantumPosition = scheduledPosition;
    auto event = scheduledMidi.cbegin();
    const auto end = scheduledMidi.cend();
    for (int offset = 0; offset < processingQuantum;)
    {
        scheduledEventMidi.clear();
        while (event != end && (*event).samplePosition <= offset)
        {
            const auto metadata = *event++;
            scheduledEventMidi.addEvent (metadata.data, metadata.numBytes, 0);
        }
        const int next = event == end ? processingQuantum
            : juce::jlimit (offset + 1, processingQuantum, (*event).samplePosition);
        const int count = next - offset;
        scheduledPosition = quantumPosition;
        if (scheduledPosition)
        {
            if (const auto time = scheduledPosition->getTimeInSeconds())
                scheduledPosition->setTimeInSeconds (*time + offset / currentSampleRate);
            if (const auto sample = scheduledPosition->getTimeInSamples())
                scheduledPosition->setTimeInSamples (*sample + offset);
            if (const auto ppq = scheduledPosition->getPpqPosition())
                if (const auto bpm = scheduledPosition->getBpm())
                    scheduledPosition->setPpqPosition (*ppq + offset / currentSampleRate * *bpm / 60.0);
        }
        juce::AudioBuffer<float> input (scheduledInput.getArrayOfWritePointers(),
                                       scheduledInput.getNumChannels(), offset, count);
        juce::AudioBuffer<float> dry (scheduledDry.getArrayOfWritePointers(),
                                     scheduledDry.getNumChannels(), offset, count);
        processBlockCore (input, scheduledEventMidi);
        readBypassDelayed (dry, count);
        offset = next;
    }
    scheduledPosition = quantumPosition;
}
''' +s[pos:]
s=s.replace('''    // A graph object is an explicit musical instruction, not a suggestion to the
    // scale quantiser. Carry its exact octave-aware target into the causal planner.
''','''    // Share Studio's MIDI + Edit Notes resolution, including the exact octave.
    // With no held MIDI note, the causal planner resumes ordinary scale tracking.
    if (apvts.getRawParameterValue ("midiTarget")->load() > 0.5f)
    {
        const int held = midiTargetNote.load (std::memory_order_relaxed);
        if (held >= 0)
            settings.forcedTargetMidi = correctionTargetForMidi ((double) held, origin, editMask);
    }

    // A graph object has the same higher authority as in Studio. Carry its exact
    // octave-aware target into the causal planner after resolving MIDI.
''',1)
a=s.index('    auto processBank = [&] (auto& engines)',s.index('void SattariAutoPitchAudioProcessor::processWithLiveEngine'))
b=s.index('\n    // Publish the causal track',a)
s=s[:a]+'''    auto processBankChunk = [&] (auto& engines, int offset, int count)
    {
        engines[0].processCorrected (buffer.getReadPointer (0) + offset,
                                     buffer.getWritePointer (0) + offset,
                                     count, settings, neuralGuideActive ? &fusedGuide : nullptr);
        correctionCents = engines[0].getCorrectionCents();
        const double scale = std::pow (2.0, correctionCents / 1200.0);
        for (int ch = 1; ch < nCh; ++ch)
            engines[(size_t) ch].process (buffer.getReadPointer (ch) + offset,
                                          buffer.getWritePointer (ch) + offset,
                                          count, scale, neuralGuideActive ? &fusedGuide : nullptr);
        tracked = engines[0].getPitchResult();
        targetMidi = engines[0].getTargetMidi();
    };
    if (extreme)
    {
        // The lead updates its ratio several times inside a processing quantum.
        // Feed followers the ratio for EACH control interval, never the final
        // ratio retroactively across the whole quantum. The remainder carries
        // across MIDI fragments and host callbacks, including non-48 kHz grids.
        for (int offset = 0; offset < n;)
        {
            const int count = juce::jmin (n - offset,
                extremeLiveEngines[0].getSamplesUntilControlUpdate());
            processBankChunk (extremeLiveEngines, offset, count);
            offset += count;
        }
    }
    else
    {
        processBankChunk (activeLiveEngines(), 0, n);
    }
''' +s[b:]
p.write_text(s)
p=r/'plugins/auto-pitch/src/PluginProcessor.h';s=p.read_text()
s=s.replace('    PitchFrame buildCorrectionFrame (PitchFrame detected) const;','    PitchFrame buildCorrectionFrame (PitchFrame detected) const;\n    int correctionTargetForMidi (double sourceMidi, const KeyOrigin& origin, int mask) const;',1)
s=s.replace('    void processScheduled (juce::AudioBuffer<float>&, juce::MidiBuffer&, bool bypassed);','    void processScheduled (juce::AudioBuffer<float>&, juce::MidiBuffer&, bool bypassed);\n    void processScheduledQuantum();',1)
s=s.replace('    juce::MidiBuffer scheduledMidi;','    juce::MidiBuffer scheduledMidi, scheduledEventMidi;',1)
p.write_text(s)
p=r/'core/include/sattari_audio_core/SattariLivePitchEngine.h';s=p.read_text()
a=s.index('class ExtremeLivePitchEngine');b=s.index('class LivePitchEngine',a)
part=s[a:b].replace('''                  double pitchScale) noexcept''','''                  double pitchScale,
                  const LivePitchTracker::Result* pitchGuide = nullptr) noexcept''',1)
part=part.replace('''        for (int done = 0; done < numSamples;)''','''        const bool guideValid = pitchGuide != nullptr && pitchGuide->voiced
                             && pitchGuide->frequencyHz > 0.0;
        for (int done = 0; done < numSamples;)''',1)
part=part.replace('''                correctionResult = result;
                if (result.voiced && result.periodSamples > 0.0)
                    fallbackPeriod = result.periodSamples;
                shifter.setControl (pitchScale, result.voiced, fallbackPeriod,''','''                correctionResult = guideValid ? *pitchGuide : result;
                if (result.voiced && result.periodSamples > 0.0)
                    fallbackPeriod = result.periodSamples;
                else if (guideValid)
                    fallbackPeriod = pitchGuide->periodSamples > 0.0
                        ? pitchGuide->periodSamples : sr / pitchGuide->frequencyHz;
                shifter.setControl (pitchScale, result.voiced || guideValid, fallbackPeriod,''',1)
s=s[:a]+part+s[b:]
a=s.index('class LivePitchEngine');part=s[a:]
part=part.replace('''                  double pitchScale) noexcept''','''                  double pitchScale,
                  const LivePitchTracker::Result* pitchGuide = nullptr) noexcept''',1)
part=part.replace('''        correctionResult = result;
        if (result.voiced && result.periodSamples > 0.0)
            fallbackPeriod = result.periodSamples;
        shifter.process (input, output, numSamples, pitchScale,
                         fallbackPeriod, result.voiced);''','''        const bool guideValid = pitchGuide != nullptr && pitchGuide->voiced
                             && pitchGuide->frequencyHz > 0.0;
        correctionResult = guideValid ? *pitchGuide : result;
        if (result.voiced && result.periodSamples > 0.0)
            fallbackPeriod = result.periodSamples;
        else if (guideValid)
            fallbackPeriod = pitchGuide->periodSamples > 0.0
                ? pitchGuide->periodSamples : sr / pitchGuide->frequencyHz;
        shifter.process (input, output, numSamples, pitchScale,
                         fallbackPeriod, result.voiced || guideValid);''',1)
s=s[:a]+part;p.write_text(s)
