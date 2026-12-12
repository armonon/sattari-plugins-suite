int SattariAutoPitchAudioProcessor::correctionTargetForMidi (double sourceMidi,
                                                             const KeyOrigin& origin,
                                                             int mask) const
{
    const auto scaleName = scaleChoices[juce::jlimit (0, scaleChoices.size() - 1, origin.scale)];
    int targetMidi = nearestScaleMidi (sourceMidi, origin.root, scaleName);
    double targetAnchorMidi = sourceMidi;
    bool hasHeldMidiTarget = false;

    if (apvts.getRawParameterValue ("midiTarget")->load() > 0.5f)
    {
        const int held = midiTargetNote.load (std::memory_order_relaxed);
        if (held >= 0)
        {
            targetMidi = held;
            targetAnchorMidi = (double) held;
            hasHeldMidiTarget = true;
        }
    }

    // Edit Notes mask: bit-N of `enabledNotes` enables pitch-class N. If the
    // scale snap landed on a blocked note, search outward for the nearest
    // enabled-AND-in-scale note. If the user has blocked literally every note
    // (mask = 0) we fall back to the un-masked target so we never produce
    // silence-on-pitch as a "feature".
    if (mask != 0)
    {
        auto pcEnabled = [mask] (int midi) { return (mask >> (((midi % 12) + 12) % 12)) & 1; };
        if (! pcEnabled (targetMidi))
        {
            int searchTarget = targetMidi;
            double bestDistance = std::numeric_limits<double>::max();
            const int centre = (int) std::round (targetAnchorMidi);
            // Search the periodic scale/mask intersection by distance to the
            // fractional source. Explicit MIDI targets retain their own anchor.
            // Ascending candidates preserve the lower-note tie break; with no
            // eligible intersection, retain the original unmasked target.
            for (int candidate = centre - 12; candidate <= centre + 12; ++candidate)
            {
                if (hasHeldMidiTarget && (candidate < 0 || candidate > 127))
                    continue;
                const int degree = ((candidate - origin.root) % 12 + 12) % 12;
                if (! pcEnabled (candidate)
                    || ! scaleAllowsDegree (degree, scaleName))
                    continue;
                const double distance = std::abs ((double) candidate - targetAnchorMidi);
                if (distance < bestDistance)
                {
                    bestDistance = distance;
                    searchTarget = candidate;
                }
            }
            targetMidi = searchTarget;
        }
    }

    return targetMidi;
}

