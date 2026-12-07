// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "../Params.h"
#include <sattari_audio_core/SattariLivePitchEngine.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace ve
{
// Lock: pitch correction on Auto Pitch's Extreme Live engine
// (sattari::dsp::ExtremeLivePitchEngine, constant ~2 ms latency, block-size invariant).
// Also keeps the hold time and pitch jitter the Performance Map uses to tell rap from singing.
class LockStage
{
public:
    void prepare (double sampleRate, int maxBlock)
    {
        sr = sampleRate;
        engine.prepare (sr, std::max (1, maxBlock), 70.0, 1100.0);
        engine.setFormantPreservation (true);
        reset();
    }

    void reset()
    {
        engine.reset();
        voiced = false;
        holdSec = jitter = 0.0f;
        lastMidi = -1.0;
        lastTarget = -1;
        hopCount = gridPos = 0;
    }

    int getLatency() const { return engine.getLatencySamples(); }

    // Preset values come in on the prototype's scale: correction 0..1, retune in ms,
    // humanize 0..1 (how much natural pitch movement survives). The mode shapes them.
    void setParams (float correction, float retuneMs, float humanize, int key, const std::array<bool, 12>& scale, int mode)
    {
        auto& s = settings;
        const bool robotic = mode == LockRobotic;
        s.amount = robotic ? 1.0 : std::clamp ((double) correction, 0.0, 1.0);

        double ms = std::max (0.0, (double) retuneMs);
        if (mode == LockNatural) ms *= 2.0;
        if (mode == LockMelodic) ms *= 0.6;
        s.retuneMilliseconds = robotic ? 0.5 : std::clamp (ms, 1.0, 400.0);

        const double human = std::clamp ((double) humanize + (mode == LockNatural ? 0.2 : 0.0), 0.0, 1.0);
        s.preserveVibrato = robotic ? 0.0 : human;
        s.noteHysteresisCents = mode == LockNatural ? 30.0 : mode == LockTight ? 18.0 : mode == LockMelodic ? 12.0 : 6.0;
        s.transitionAmount = mode == LockNatural ? 0.4 : mode == LockTight ? 0.7 : mode == LockMelodic ? 0.9 : 1.0;
        s.forcedTargetMidi = -1;
        s.pitchOffsetCents = 0.0;
        s.referenceHz = 440.0;

        // The scale mask is relative to the key; the planner wants absolute pitch classes C..B.
        const int root = ((key % 12) + 12) % 12;
        for (int pc = 0; pc < 12; ++pc)
            s.enabledNotes[(size_t) ((root + pc) % 12)] = scale[(size_t) pc];
    }

    // Mono, in place. Called with the processor's fixed control chunks.
    void process (float* x, int n) noexcept
    {
        engine.processCorrected (x, x, n, settings);
        // Track only on the fixed grid counted from playback start, so a host block that
        // splits a chunk does not change what the Performance Map sees.
        gridPos += n;
        while (gridPos >= gridSamples)
        {
            gridPos -= gridSamples;
            track();
        }
    }

    bool isVoiced() const     { return voiced; }
    float getHoldSec() const  { return holdSec; }  // how long the current note has been held
    float getJitter() const   { return jitter; }   // smoothed semitone movement per ~5 ms hop

private:
    void track() noexcept
    {
        const auto r = engine.getPitchResult();
        voiced = r.voiced && r.frequencyHz > 0.0;
        const float sec = (float) gridSamples / (float) sr;

        const int target = engine.getTargetMidi();
        if (! voiced) holdSec = 0.0f;
        else if (target != lastTarget) holdSec = 0.0f;
        else holdSec += sec;
        lastTarget = voiced ? target : -1;

        // Jitter is measured on a fixed ~5 ms hop (a whole number of grid steps).
        const int hopSteps = std::max (1, (int) std::lround (sr * 0.00533 / gridSamples));
        if (++hopCount < hopSteps) return;
        hopCount = 0;

        if (voiced)
        {
            const double midi = 69.0 + 12.0 * std::log2 (r.frequencyHz / 440.0);
            const float move = lastMidi > 0.0 ? (float) std::min (2.0, std::abs (midi - lastMidi)) : 0.0f;
            jitter += 0.1f * (move - jitter);
            lastMidi = midi;
        }
        else
        {
            lastMidi = -1.0;
        }
    }

    double sr = 48000.0;
    sattari::dsp::ExtremeLivePitchEngine engine;
    sattari::dsp::LiveCorrectionPlanner::Settings settings;
    bool voiced = false;
    float holdSec = 0.0f, jitter = 0.0f;
    double lastMidi = -1.0;
    int lastTarget = -1, hopCount = 0, gridPos = 0;
    static constexpr int gridSamples = 32;   // matches the processor's control chunk
};
} // namespace ve
