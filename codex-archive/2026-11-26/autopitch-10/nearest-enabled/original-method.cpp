int SattariAutoPitchAudioProcessor::correctionTargetForMidi (double sourceMidi,
                                                             const KeyOrigin& origin,
                                                             int mask) const
{
    const auto scaleName = scaleChoices[juce::jlimit (0, scaleChoices.size() - 1, origin.scale)];
    int targetMidi = nearestScaleMidi (sourceMidi, origin.root, scaleName);

    if (apvts.getRawParameterValue ("midiTarget")->load() > 0.5f)
    {
        const int held = midiTargetNote.load (std::memory_order_relaxed);
        if (held >= 0)
            targetMidi = held;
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
            for (int radius = 1; radius <= 12 && ! pcEnabled (searchTarget); ++radius)
            {
                const int down = targetMidi - radius;
                const int up   = targetMidi + radius;
                // Honour scale: candidate must be in-scale AND enabled. Chromatic
                // mode passes the in-scale check trivially.
                auto inScale = [&] (int m) {
                    if (scaleName == "chromatic") return true;
                    const int deg = ((m - origin.root) % 12 + 12) % 12;
                    return scaleAllowsDegree (deg, scaleName);
                };
                if (inScale (down) && pcEnabled (down)) { searchTarget = down; break; }
                if (inScale (up)   && pcEnabled (up))   { searchTarget = up;   break; }
            }
            targetMidi = searchTarget;
        }
    }

    return targetMidi;
}

