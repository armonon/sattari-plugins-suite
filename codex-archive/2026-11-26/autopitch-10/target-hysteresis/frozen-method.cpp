void SattariAutoPitchAudioProcessor::applyTargetHysteresis (PitchFrame& frame, double hopSec)
{
    // Explicit targets (MIDI / graph edits) are exact requests, never held.
    if (! targetHysteresisEnabled
        || apvts.getRawParameterValue ("midiTarget")->load() > 0.5f
        || apvts.getRawParameterValue ("usePitchEdits")->load() > 0.5f)
    {
        heldTargetMidi = -1;
        return;
    }

    if (! frame.voiced)
    {
        heldTargetSilentSec += hopSec;
        if (heldTargetSilentSec > 0.150)
            heldTargetMidi = -1;             // a new phrase starts fresh
        return;
    }
    heldTargetSilentSec = 0.0;

    // A key, scale or Edit-Notes change redefines which notes are legal. The held
    // target was chosen under the old rules and may now be out of scale or
    // blocked, so drop it instead of letting it sit there for up to 120 ms.
    if (frame.targetContext != heldTargetContext)
    {
        heldTargetContext = frame.targetContext;
        heldTargetMidi = -1;
    }

    const int nearest = juce::roundToInt (frame.targetMidi);
    if (heldTargetMidi < 0 || nearest == heldTargetMidi)
    {
        heldTargetMidi = nearest;
        heldTargetAwaySec = 0.0;
        return;
    }

    // Switch once the new note is nearer by more than half a semitone (25 c past
    // the midpoint between neighbouring semitones) or the pitch has stayed nearer
    // it for 120 ms. Real note changes (>= 100 c) switch immediately.
    constexpr double switchMarginSemis = 0.5;
    constexpr double switchAfterSec    = 0.120;
    const double margin = std::abs (frame.midi - (double) heldTargetMidi) - std::abs (frame.midi - (double) nearest);
    heldTargetAwaySec += hopSec;
    if (margin > switchMarginSemis || heldTargetAwaySec >= switchAfterSec)
    {
        heldTargetMidi = nearest;
        heldTargetAwaySec = 0.0;
        return;
    }

    frame.targetMidi = (double) heldTargetMidi;
    frame.correctionCents = (frame.targetMidi - frame.midi) * 100.0;
}

