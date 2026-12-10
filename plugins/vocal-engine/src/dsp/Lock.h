// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "../Params.h"
#include "Common.h"
#include <sattari_audio_core/SattariLivePitchEngine.h>
#include <sattari_audio_core/SattariVoxAnalyzer.h>
#include <sattari_audio_core/SattariVoxSynthEngine.h>
#include <sattari_audio_core/SattariVocoderBank.h>
#include <vector>
#include <algorithm>
#include <array>
#include <cmath>

namespace ve
{
// Lock: pitch correction on Auto Pitch's Extreme Live engine
// (sattari::dsp::ExtremeLivePitchEngine, constant ~2 ms latency, block-size invariant).
// Also keeps the hold time and pitch jitter the Performance Map uses to tell rap from singing.
//
// Vox (v0.3): VoxSynth's analyser follows the singer, a VoxSynth voice plays that pitch
// quantised to the key, and a vocoder gives it the corrected vocal's articulation. VoxBlend
// mixes this tuned synth voice with the corrected vocal: the hard-tuned / talkbox sound.
class LockStage
{
public:
    void prepare (double sampleRate, int maxBlock)
    {
        sr = sampleRate;
        engine.prepare (sr, std::max (1, maxBlock), 70.0, 1100.0);
        engine.setFormantPreservation (true);
        sattari::dsp::VoxAnalyzer::Config cfg;
        cfg.hop = 256;
        cfg.fastPitch = true;   // FFT difference function: about 1.5 ms less per hop at 48 kHz
        analyzer.prepare (sr, cfg);
        frames.resize ((size_t) analyzer.maxFramesForBlock (std::max (64, maxBlock)) + 2);
        synth.prepare (sr);
        sattari::dsp::VoxSynthEngine::Params vp;
        vp.osc1Wave = sattari::dsp::VoxSynthEngine::Saw;
        vp.osc2Wave = sattari::dsp::VoxSynthEngine::Square;
        vp.osc2Detune = 5.0f;
        vp.mix = 0.35f;
        vp.glideMs = 8.0f;
        vp.filterBaseHz = 700.0f;
        vp.filterAmount = 1.2f;
        vp.filterReso = 0.15f;
        vp.quantize = 1.0f;
        vp.level = 0.8f;
        synth.setParams (vp);
        vocoder.prepare (sr, 20, 110.0, 9000.0);
        blendCoef = poleCoef (sr, 30.0);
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
        analyzer.reset();
        synth.reset();
        vocoder.reset();
        voxFrame = {};
        blend = 0.0f;
        voxOn = false;
    }

    int getLatency() const { return engine.getLatencySamples(); }

    // Preset values come in on the prototype's scale: correction 0..1, retune in ms,
    // humanize 0..1 (how much natural pitch movement survives). The mode shapes them.
    void setParams (float correction, float retuneMs, float humanize, int key, const std::array<bool, 12>& scale, int mode,
                    float voxBlend = 0.0f, float glide = 0.0f)
    {
        auto& s = settings;
        const bool robotic = mode == LockRobotic;
        voxTarget = juce::jlimit (0.0f, 1.0f, voxBlend);
        s.amount = robotic ? 1.0 : std::clamp ((double) correction, 0.0, 1.0);

        double ms = std::max (0.0, (double) retuneMs);
        if (mode == LockNatural) ms *= 2.0;
        if (mode == LockMelodic) ms *= 0.6;
        if (mode == LockVox) ms *= 0.5;
        s.retuneMilliseconds = robotic ? 0.5 : std::clamp (ms, 1.0, 400.0);

        const double human = std::clamp ((double) humanize + (mode == LockNatural ? 0.2 : 0.0), 0.0, 1.0);
        s.preserveVibrato = robotic ? 0.0 : human;
        s.noteHysteresisCents = mode == LockNatural ? 30.0 : mode == LockTight ? 18.0 : mode == LockMelodic ? 12.0 : mode == LockVox ? 10.0 : 6.0;
        const double transition = mode == LockNatural ? 0.4 : mode == LockTight ? 0.7 : mode == LockMelodic ? 0.9 : 1.0;
        s.transitionAmount = std::clamp (transition + (double) glide, 0.0, 1.0);
        s.forcedTargetMidi = -1;
        s.pitchOffsetCents = 0.0;
        s.referenceHz = 440.0;

        // The scale mask is relative to the key; the planner wants absolute pitch classes C..B.
        const int root = ((key % 12) + 12) % 12;
        for (int pc = 0; pc < 12; ++pc)
            s.enabledNotes[(size_t) ((root + pc) % 12)] = scale[(size_t) pc];
        setMidiAndTuning (-1, nullptr, 0.0f, 440.0f);   // the defaults; LockUnit sets the live values next
    }

    // Lock (v0.4), after setParams: a MIDI note to lock to (-1: none), held MIDI notes as the
    // scale (absolute pitch classes C..B, or nullptr), a transpose in cents and the concert
    // pitch the note grid is anchored to (A4, Hz).
    void setMidiAndTuning (int midiNote, const std::array<bool, 12>* chord, float transposeCents, float referenceHz)
    {
        auto& s = settings;
        s.referenceHz = juce::jlimit (400.0, 480.0, (double) referenceHz);
        s.pitchOffsetCents = juce::jlimit (-1200.0, 1200.0, (double) transposeCents);
        std::array<bool, 12> notes = s.enabledNotes;
        if (midiNote >= 0)
        {
            s.forcedTargetMidi = juce::jlimit (0, 127, midiNote);
            notes.fill (false);
            notes[(size_t) (s.forcedTargetMidi % 12)] = true;
        }
        else if (chord != nullptr)
        {
            s.enabledNotes = *chord;
            notes = *chord;
        }
        if (notes != voxScale)
        {
            voxScale = notes;
            bool mask[12];
            for (int pc = 0; pc < 12; ++pc) mask[pc] = voxScale[(size_t) pc];
            synth.setScale (mask);
        }
    }

    // Mono, in place. Called with the processor's fixed control chunks.
    void process (float* x, int n) noexcept
    {
        if (gridPos == 0)   // on the control grid only, so the result is block-size independent
        {
            const bool wantVox = voxTarget > 0.0005f || blend > 0.0001f;
            if (wantVox && ! voxOn) { synth.reset(); vocoder.reset(); }
            voxOn = wantVox;
        }
        if (voxOn)
        {
            // VoxSynth's analyser hears the raw voice (its pitch, level and vowel); the hop is
            // a multiple of the control grid, so frames always complete at a grid boundary.
            const int produced = analyzer.process (x, n, frames.data(), (int) frames.size());
            if (produced > 0) voxFrame = frames[(size_t) produced - 1];
        }

        engine.processCorrected (x, x, n, settings);

        if (voxOn)
        {
            float tone[64], voc[64];
            synth.render (tone, n);
            vocoder.process (tone, x, voc, n, 1.0f);
            for (int i = 0; i < n; ++i)
            {
                blend = voxTarget + blendCoef * (blend - voxTarget);
                x[i] = x[i] * (1.0f - 0.6f * blend) + voc[i] * blend * 5.0f;
            }
        }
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
    // The note being sung (before correction, A4 = 440), or -1.
    int getSungNote() const   { return voiced && lastMidi > 0.0 ? (int) std::lround (lastMidi) : -1; }
    float getHoldSec() const  { return holdSec; }  // how long the current note has been held
    float getJitter() const   { return jitter; }   // smoothed semitone movement per ~5 ms hop

private:
    void track() noexcept
    {
        if (voxOn)
            synth.setTarget (voxFrame.voiced ? voxFrame.frequencyHz : 0.0f, voxFrame.voiced ? 0.8f : 0.0f,
                             voxFrame.centroidHz, voxFrame.voiced);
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
    sattari::dsp::VoxAnalyzer analyzer;
    std::vector<sattari::dsp::VoxAnalyzer::Frame> frames;
    sattari::dsp::VoxAnalyzer::Frame voxFrame;
    sattari::dsp::VoxSynthEngine synth;
    sattari::dsp::VocoderBank vocoder;
    std::array<bool, 12> voxScale {};
    float voxTarget = 0.0f, blend = 0.0f, blendCoef = 0.0f;
    bool voxOn = false;
    sattari::dsp::LiveCorrectionPlanner::Settings settings;
    bool voiced = false;
    float holdSec = 0.0f, jitter = 0.0f;
    double lastMidi = -1.0;
    int lastTarget = -1, hopCount = 0, gridPos = 0;
    static constexpr int gridSamples = 32;   // matches the processor's control chunk
};
} // namespace ve
