// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"
#include "../Params.h"
#include <sattari_audio_core/SattariLivePitchEngine.h>
#include <sattari_audio_core/SattariVoxAnalyzer.h>
#include <sattari_audio_core/SattariVoxSynthEngine.h>
#include <sattari_audio_core/SattariVocoderBank.h>
#include <sattari_audio_core/SattariHarmonyVoicing.h>
#include <array>

namespace ve
{
// Layers: four independent paths, each rendered to its own stereo bus.
//
//   Double   up to four artificial double-tracks (drifting timing, pitch and tone)
//   Wide     a left/right pair, micro-pitch-shifted up and down with different timing;
//            high-passed so the low end stays centred, and never phase-inverted, so the
//            mono sum keeps its level
//   Harmony  up to four pitch-shifted copies of the real voice (Auto Pitch's Extreme
//            shifter, formants preserved) on diatonic intervals of the key
//   Choir    an ensemble: four chord voices of the real voice fanned into up to three
//            copies each with independent timing, pitch drift, tone, level and position,
//            blended with a VoxSynth choir: VoxSynth's analyser follows the singer, four
//            VoxSynth voices play the chord (scale-quantised by VoxSynth), and a vocoder
//            shapes them with the singer's own articulation
//
// Every path keeps running only while its level is up; it resets when it comes back, and
// its level ramps from zero, so enabling a path never clicks. Control updates happen on a
// fixed 32-sample grid counted from reset, so output does not depend on the host block size.
class LayersEngine
{
public:
    static constexpr int maxChunk = 64;
    static constexpr int grid = 32;

    struct Settings
    {
        float doubleMix = 0.0f, doubleWidth = 0.7f, doubleDetune = 6.0f, doubleDelayMs = 15.0f, doubleCount = 2.0f;
        float wideMix = 0.0f, wideDetune = 9.0f, wideDelayMs = 9.0f;
        float harmonyMix = 0.0f, harmonyVoices = 2.0f, harmonySpread = 0.6f, harmonyHumanize = 0.4f;
        float choirMix = 0.0f, choirSize = 2.0f, choirSpread = 0.8f, choirHumanize = 0.5f, choirDistance = 0.35f, choirVox = 0.35f;
        int key = 9;            // 0 = C
        int scaleIndex = 0;     // ve::scaleNames() order
    };

    struct Output
    {
        float dblL[maxChunk], dblR[maxChunk], wideL[maxChunk], wideR[maxChunk];
        float harL[maxChunk], harR[maxChunk], choL[maxChunk], choR[maxChunk];
    };

    static constexpr std::array<int, 4> harmonyDegrees { 2, 4, -3, 7 };   // 3rd up, 5th up, 4th down, octave up
    static constexpr std::array<int, 4> choirDegrees { 0, 2, 4, -3 };     // unison, 3rd, 5th, 4th down

    void prepare (double sampleRate)
    {
        sr = sampleRate;
        tracker.prepare (sr, 70.0, 1100.0, 128);
        sattari::dsp::VoxAnalyzer::Config cfg;
        cfg.hop = 256;
        cfg.fastPitch = true;   // FFT difference function: about 2 ms less per hop at 48 kHz
        vox.prepare (sr, cfg);
        voxFrames.resize ((size_t) vox.maxFramesForBlock (maxChunk) + 2);
        for (auto& s : harmonyShift) { s.prepare (sr, maxChunk); s.setWideCycleAlignment (true); s.setFormantPreservation (true); }
        for (auto& s : choirShift)   { s.prepare (sr, maxChunk); s.setWideCycleAlignment (true); }
        for (auto& s : wideShift)    { s.prepare (sr, maxChunk); s.setWideCycleAlignment (true); }
        for (auto& v : voxVoices) v.prepare (sr);
        vocoderL.prepare (sr, 16, 120.0, 8000.0);
        vocoderR.prepare (sr, 16, 120.0, 8000.0);
        leadHistory.prepare ((int) (sr * 0.25) + 8);
        for (auto& d : harmonyDelay) d.prepare ((int) (sr * 0.1) + 8);
        for (auto& d : choirDelay) d.prepare ((int) (sr * 0.2) + 8);
        for (auto& d : wideDelay) d.prepare ((int) (sr * 0.06) + 8);
        for (auto& f : wideHp) f.highpass (sr, 140.0);
        for (int i = 0; i < 4; ++i) doubles[(size_t) i].tone.lowpass (sr, doubleTone[(size_t) i]);
        driftCoef = poleCoef (sr, 250.0);
        mixCoef = poleCoef (sr, 30.0);
        sattari::dsp::VoxSynthEngine::Params vp;
        vp.osc1Wave = sattari::dsp::VoxSynthEngine::Saw;
        vp.osc2Wave = sattari::dsp::VoxSynthEngine::Saw;
        vp.osc2Detune = 9.0f;
        vp.mix = 0.5f;
        vp.glideMs = 25.0f;
        vp.filterBaseHz = 500.0f;
        vp.filterAmount = 1.0f;
        vp.filterReso = 0.1f;
        vp.quantize = 1.0f;
        vp.level = 0.6f;
        for (auto& v : voxVoices) v.setParams (vp);
        prepareChoirTones();
        reset();
    }

    void reset()
    {
        tracker.reset();
        vox.reset();
        for (auto& s : harmonyShift) s.reset();
        for (auto& s : choirShift) s.reset();
        for (auto& s : wideShift) s.reset();
        for (auto& v : voxVoices) v.reset();
        vocoderL.reset(); vocoderR.reset();
        leadHistory.reset();
        for (auto& d : harmonyDelay) d.reset();
        for (auto& d : choirDelay) d.reset();
        for (auto& d : wideDelay) d.reset();
        for (auto& f : wideHp) f.reset();
        for (int i = 0; i < 4; ++i)
        {
            auto& v = doubles[(size_t) i];
            v.rng.setSeed (1000 + i * 77);
            v.drift = v.target = 0.0f;
            v.count = 0;
            v.tone.reset();
        }
        for (int i = 0; i < 12; ++i)
        {
            auto& c = copies[(size_t) i];
            c.rng.setSeed (5000 + i * 131);
            c.drift = c.target = 0.0f;
            c.wander = c.wanderTarget = 0.0f;
            c.count = 0;
            c.tone.reset();
        }
        humanRng.setSeed (777);
        for (auto& h : harmonyDrift) h = 0.0f;
        for (auto& h : harmonyDriftTarget) h = 0.0f;
        gridPos = 0;
        leadNote = -1;
        voiced = false;
        periodSamples = sr / 180.0;
        leadHz = 0.0f;
        voxAmp = voxCentroid = 0.0f;
        voxVoiced = false;
        dblGain = wideGain = harGain = choGain = 0.0f;
        dblOn = wideOn = harOn = choOn = false;
        trackOn = voxOn = false;
        harmonyNotes.fill (-1);
        choirNotes.fill (-1);
    }

    void setSettings (const Settings& s)
    {
        settings = s;
        if (s.key != lastKey || s.scaleIndex != lastScale)
        {
            lastKey = s.key; lastScale = s.scaleIndex;
            bool mask[12] {};
            const auto rel = scaleMask (s.scaleIndex);
            for (int pc = 0; pc < 12; ++pc) mask[(pc + s.key) % 12] = rel[(size_t) pc];
            for (auto& v : voxVoices) v.setScale (mask);
        }
    }

    // Note the singer is on (rounded, held with hysteresis), and the notes each voice sings.
    int getLeadNote() const { return leadNote; }
    int getHarmonyNote (int v) const { return harmonyNotes[(size_t) juce::jlimit (0, 3, v)]; }
    int getChoirNote (int v) const   { return choirNotes[(size_t) juce::jlimit (0, 3, v)]; }

    void process (const float* lead, int n, Output& out) noexcept
    {
        jassert (n <= maxChunk);
        for (int done = 0; done < n;)
        {
            if (gridPos == 0) updateControl();
            const int count = std::min (n - done, grid - gridPos);
            renderRun (lead + done, count, out, done);
            gridPos = (gridPos + count) % grid;
            done += count;
        }
    }

private:
    // ---- musical planning ----
    static sattari::dsp::ScaleId scaleId (int index)
    {
        using sattari::dsp::ScaleId;
        static constexpr ScaleId ids[] = { ScaleId::ChromaticOff, ScaleId::Major, ScaleId::Minor, ScaleId::HarmMinor,
                                           ScaleId::PentaMaj, ScaleId::PentaMin, ScaleId::Dorian };
        return ids[juce::jlimit (0, 6, index)];
    }

    // A diatonic interval in the key; with Chromatic, intervals are taken from a major
    // scale on the sung note (a "3rd" is then a major third, never a whole tone).
    int shiftByDegrees (int note, int degrees) const
    {
        if (degrees == 0) return note;
        if (settings.scaleIndex == 0)
        {
            static constexpr int major[] = { 0, 2, 4, 5, 7, 9, 11 };
            const int octave = degrees >= 0 ? degrees / 7 : -((-degrees + 6) / 7);
            const int idx = degrees - octave * 7;
            return note + octave * 12 + major[idx];
        }
        return sattari::harmony::diatonicShift (note, settings.key, scaleId (settings.scaleIndex), degrees);
    }

    void updateControl() noexcept
    {
        const auto& s = settings;
        // Path levels (smoothed per sample in renderRun) and activity.
        auto activate = [] (bool& on, float target, float gain, auto&& resetFn)
        {
            const bool want = target > 0.0005f || gain > 0.0001f;
            if (want && ! on) resetFn();
            on = want;
        };
        activate (dblOn, s.doubleMix, dblGain, [] {});
        activate (wideOn, s.wideMix, wideGain, [this] { for (auto& x : wideShift) x.reset(); for (auto& d : wideDelay) d.reset(); for (auto& f : wideHp) f.reset(); });
        activate (harOn, s.harmonyMix, harGain, [this] { for (auto& x : harmonyShift) x.reset(); for (auto& d : harmonyDelay) d.reset(); });
        activate (choOn, s.choirMix, choGain, [this] { for (auto& x : choirShift) x.reset(); for (auto& d : choirDelay) d.reset();
                                                       for (auto& v : voxVoices) v.reset(); vocoderL.reset(); vocoderR.reset(); });

        // Analysis runs only for the paths that use it: the pitch tracker for Wide, Harmony
        // and Choir (their shifters follow the sung period), VoxSynth's analyser for Choir.
        // Doubles need neither. Decided on the grid, so the result stays block-size invariant.
        const bool needPitch = wideOn || harOn || choOn;
        if (needPitch && ! trackOn) tracker.reset();
        trackOn = needPitch;
        if (choOn && ! voxOn) { vox.reset(); voxVoiced = false; voxAmp = voxCentroid = 0.0f; }
        voxOn = choOn;

        const auto r = tracker.getResult();
        voiced = trackOn && r.voiced && r.frequencyHz > 0.0;
        if (voiced)
        {
            periodSamples = r.periodSamples > 0.0 ? r.periodSamples : sr / r.frequencyHz;
            leadHz = (float) r.frequencyHz;
            const double midi = 69.0 + 12.0 * std::log2 (r.frequencyHz / 440.0);
            if (leadNote < 0 || std::abs (midi - (double) leadNote) > 0.62) leadNote = (int) std::lround (midi);
        }
        else
        {
            leadNote = -1;
        }

        // Humanize drift for harmony voices: slow random cents offsets.
        const float sec = (float) grid / (float) sr;
        for (int v = 0; v < 4; ++v)
        {
            if (humanRng.nextFloat() < sec * 1.5f) harmonyDriftTarget[(size_t) v] = humanRng.nextFloat() * 2.0f - 1.0f;
            harmonyDrift[(size_t) v] += (harmonyDriftTarget[(size_t) v] - harmonyDrift[(size_t) v]) * std::min (1.0f, sec * 2.0f);
        }

        const double smoothing = 1.0 - std::pow (0.55, (double) grid / (sr / 750.0));
        if (harOn)
            for (int v = 0; v < 4; ++v)
            {
                const int target = leadNote >= 0 ? shiftByDegrees (leadNote, harmonyDegrees[(size_t) v]) : -1;
                harmonyNotes[(size_t) v] = target;
                const float cents = harmonyDrift[(size_t) v] * 9.0f * s.harmonyHumanize;
                const double semis = target >= 0 ? juce::jlimit (-12, 12, target - leadNote) : 0;
                harmonyShift[(size_t) v].setControl (std::exp2 ((semis + cents / 100.0) / 12.0), voiced, periodSamples, smoothing, true);
            }
        if (choOn)
            for (int v = 0; v < 4; ++v)
            {
                const int target = leadNote >= 0 ? shiftByDegrees (leadNote, choirDegrees[(size_t) v]) : -1;
                choirNotes[(size_t) v] = target;
                // Unison copies need a little detune, or the ensemble collapses onto the lead.
                const float cents = (v == 0 ? 7.0f : 0.0f) + harmonyDrift[(size_t) ((v + 2) % 4)] * 10.0f * s.choirHumanize;
                const double semis = target >= 0 ? juce::jlimit (-12, 12, target - leadNote) : 0;
                choirShift[(size_t) v].setControl (std::exp2 ((semis + cents / 100.0) / 12.0), voiced, periodSamples, smoothing, true);
                // VoxSynth chord voice: the singer's continuous pitch moved by the interval,
                // then scale-quantised by VoxSynth itself.
                const float hz = voxVoiced && leadHz > 0.0f ? leadHz * (float) std::exp2 (semis / 12.0) : 0.0f;
                voxVoices[(size_t) v].setTarget (hz, voxVoiced ? 0.8f : 0.0f, voxCentroid, voxVoiced && hz > 0.0f);
            }
        if (wideOn)
        {
            const double c = s.wideDetune / 1200.0;
            wideShift[0].setControl (std::exp2 (c), voiced, periodSamples, smoothing, true);
            wideShift[1].setControl (std::exp2 (-c), voiced, periodSamples, smoothing, true);
        }
    }

    void renderRun (const float* in, int n, Output& out, int offset) noexcept
    {
        const auto& s = settings;
        // Analysis (sample-accurate, partition independent).
        if (trackOn) tracker.process (in, n);
        const int frames = voxOn ? vox.process (in, n, voxFrames.data(), (int) voxFrames.size()) : 0;
        for (int f = 0; f < frames; ++f)
        {
            const auto& fr = voxFrames[(size_t) f];
            voxVoiced = fr.voiced;
            voxAmp = fr.amplitude;
            voxCentroid = fr.centroidHz;
        }

        float* dl = out.dblL + offset; float* dr = out.dblR + offset;
        float* wl = out.wideL + offset; float* wr = out.wideR + offset;
        float* hl = out.harL + offset; float* hr = out.harR + offset;
        float* cl = out.choL + offset; float* cr = out.choR + offset;
        for (int i = 0; i < n; ++i) dl[i] = dr[i] = wl[i] = wr[i] = hl[i] = hr[i] = cl[i] = cr[i] = 0.0f;

        for (int i = 0; i < n; ++i) leadHistory.push (in[i]);

        if (dblOn) renderDoubles (in, n, dl, dr);
        if (wideOn) renderWide (in, n, wl, wr);
        if (harOn) renderHarmony (in, n, hl, hr);
        if (choOn) renderChoir (in, n, cl, cr);

        // Path levels.
        for (int i = 0; i < n; ++i)
        {
            dblGain = s.doubleMix + mixCoef * (dblGain - s.doubleMix);
            wideGain = s.wideMix + mixCoef * (wideGain - s.wideMix);
            harGain = s.harmonyMix + mixCoef * (harGain - s.harmonyMix);
            choGain = s.choirMix + mixCoef * (choGain - s.choirMix);
            dl[i] *= dblGain; dr[i] *= dblGain;
            wl[i] *= wideGain; wr[i] *= wideGain;
            hl[i] *= harGain; hr[i] *= harGain;
            cl[i] *= choGain; cr[i] *= choGain;
        }
    }

    // ---- Double ----
    void renderDoubles (const float* in, int n, float* outL, float* outR) noexcept
    {
        juce::ignoreUnused (in);
        const auto& s = settings;
        const float base = std::max (1.0f, s.doubleDelayMs) * 0.001f * (float) sr;
        const float driftAmp = std::max (0.0f, s.doubleDetune) / 1200.0f * 0.693f * (float) sr / (juce::MathConstants<float>::twoPi * 0.7f);
        const float width = juce::jlimit (0.0f, 1.0f, s.doubleWidth);
        const float count = juce::jlimit (1.0f, 4.0f, s.doubleCount);
        for (int i = 0; i < n; ++i)
        {
            // History has already been pushed for this run; read relative to sample i.
            const int back = n - 1 - i;
            float l = 0.0f, r = 0.0f;
            for (int k = 0; k < 4; ++k)
            {
                const float g = juce::jlimit (0.0f, 1.0f, count - (float) k);
                auto& v = doubles[(size_t) k];
                if (--v.count <= 0)
                {
                    v.count = (int) (sr * (0.35 + 0.2 * k));
                    v.target = v.rng.nextFloat() * 2.0f - 1.0f;
                }
                v.drift = v.target + driftCoef * (v.drift - v.target);
                if (g <= 0.0f) continue;
                const float d = base * doubleSpacing[(size_t) k] + driftAmp * (1.0f + v.drift) + 2.0f;
                const int whole = (int) d;   // `back` goes on the integer part (block-size independent)
                const float smp = v.tone.process (leadHistory.readFrac (whole + back, d - (float) whole)) * 0.9f * g;
                // A single double sits near the centre; it spreads as the second one arrives.
                const float spread = width * (k < 2 ? 1.0f : 0.6f) * (k == 0 ? juce::jlimit (0.0f, 1.0f, count - 1.0f) : 1.0f);
                const float near = 0.5f + 0.5f * spread, far = 0.5f - 0.5f * spread;
                if (k % 2 == 0) { l += smp * near; r += smp * far; }
                else            { l += smp * far;  r += smp * near; }
            }
            outL[i] = l;
            outR[i] = r;
        }
    }

    // ---- Wide ----
    void renderWide (const float* in, int n, float* outL, float* outR) noexcept
    {
        const auto& s = settings;
        float a[maxChunk], b[maxChunk];
        wideShift[0].render (in, a, n);
        wideShift[1].render (in, b, n);
        const int dL = (int) (juce::jlimit (0.0f, 30.0f, s.wideDelayMs) * 0.001f * (float) sr);
        const int dR = (int) (juce::jlimit (0.0f, 30.0f, s.wideDelayMs) * 1.27f * 0.001f * (float) sr) + 1;
        for (int i = 0; i < n; ++i)
        {
            wideDelay[0].push (a[i]);
            wideDelay[1].push (b[i]);
            outL[i] = wideHp[1].process (wideHp[0].process (wideDelay[0].read (dL))) * 0.8f;
            outR[i] = wideHp[3].process (wideHp[2].process (wideDelay[1].read (dR))) * 0.8f;
        }
    }

    // ---- Harmony ----
    void renderHarmony (const float* in, int n, float* outL, float* outR) noexcept
    {
        const auto& s = settings;
        const float voices = juce::jlimit (1.0f, 4.0f, s.harmonyVoices);
        const float spread = juce::jlimit (0.0f, 1.0f, s.harmonySpread);
        float y[maxChunk];
        for (int v = 0; v < 4; ++v)
        {
            const float g = juce::jlimit (0.0f, 1.0f, voices - (float) v);
            harmonyShift[(size_t) v].render (in, y, n);
            const float pan = harmonyPan[(size_t) v] * spread;
            const float gl = std::sqrt (0.5f * (1.0f - pan)), gr = std::sqrt (0.5f * (1.0f + pan));
            const float delayMs = harmonyTiming[(size_t) v] * s.harmonyHumanize;
            const int d = (int) (delayMs * 0.001f * (float) sr);
            for (int i = 0; i < n; ++i)
            {
                harmonyDelay[(size_t) v].push (y[i]);
                const float smp = harmonyDelay[(size_t) v].read (d) * g * 0.8f;
                outL[i] += smp * gl;
                outR[i] += smp * gr;
            }
        }
    }

    // ---- Choir ----
    void renderChoir (const float* in, int n, float* outL, float* outR) noexcept
    {
        const auto& s = settings;
        const float size = juce::jlimit (1.0f, 3.0f, s.choirSize);
        const float spread = juce::jlimit (0.0f, 1.0f, s.choirSpread);
        const float human = juce::jlimit (0.0f, 1.0f, s.choirHumanize);
        const float choirDist = juce::jlimit (0.0f, 1.0f, s.choirDistance);
        const float voxAmount = juce::jlimit (0.0f, 1.0f, s.choirVox);
        const float realAmount = 1.0f - voxAmount;
        const float distGain = 1.0f - 0.4f * choirDist;
        const float distPre = 40.0f * choirDist * 0.001f * (float) sr;

        float y[maxChunk];
        if (realAmount > 0.001f)
        {
            for (int v = 0; v < 4; ++v)
            {
                choirShift[(size_t) v].render (in, y, n);
                for (int i = 0; i < n; ++i) choirDelay[(size_t) v].push (y[i]);
                for (int c = 0; c < 3; ++c)
                {
                    const float g = juce::jlimit (0.0f, 1.0f, size - (float) c);
                    auto& cp = copies[(size_t) (v * 3 + c)];
                    const int idx = v * 3 + c;
                    const float pan = ((float) ((idx * 7) % 12) / 11.0f * 2.0f - 1.0f) * spread;
                    const float gl = std::sqrt (0.5f * (1.0f - pan)), gr = std::sqrt (0.5f * (1.0f + pan));
                    const float baseDelay = (10.0f + 23.0f * (float) c + 7.0f * (float) v) * 0.001f * (float) sr + distPre;
                    const float driftDepth = (0.4f + 4.0f * human) * 0.001f * (float) sr;
                    for (int i = 0; i < n; ++i)
                    {
                        if (--cp.count <= 0)
                        {
                            cp.count = (int) (sr * (0.4 + 0.15 * (idx % 5)));
                            cp.target = cp.rng.nextFloat() * 2.0f - 1.0f;
                            cp.wanderTarget = (cp.rng.nextFloat() * 2.0f - 1.0f) * human;
                        }
                        cp.drift = cp.target + driftCoef * (cp.drift - cp.target);
                        cp.wander = cp.wanderTarget + driftCoef * (cp.wander - cp.wanderTarget);
                        if (g <= 0.0f) continue;
                        const int back = n - 1 - i;
                        const float d = baseDelay + driftDepth * (1.0f + cp.drift) + 2.0f;
                        const int whole = (int) d;   // `back` goes on the integer part (block-size independent)
                        const float levelWander = dbToGain (2.5f * cp.wander);
                        const float smp = cp.tone.process (choirDelay[(size_t) v].readFrac (whole + back, d - (float) whole)) * g * levelWander * distGain * realAmount * 0.42f;
                        outL[i] += smp * gl;
                        outR[i] += smp * gr;
                    }
                }
            }
        }

        if (voxAmount > 0.001f)
        {
            float carrierL[maxChunk] {}, carrierR[maxChunk] {}, v1[maxChunk];
            for (int v = 0; v < 4; ++v)
            {
                voxVoices[(size_t) v].render (v1, n);
                const float pan = harmonyPan[(size_t) v] * spread;
                for (int i = 0; i < n; ++i)
                {
                    carrierL[i] += v1[i] * (0.5f - 0.5f * pan);
                    carrierR[i] += v1[i] * (0.5f + 0.5f * pan);
                }
            }
            float vl[maxChunk], vr[maxChunk];
            vocoderL.process (carrierL, in, vl, n, 1.0f);
            vocoderR.process (carrierR, in, vr, n, 1.0f);
            for (int i = 0; i < n; ++i)
            {
                outL[i] += vl[i] * voxAmount * distGain * 6.0f;
                outR[i] += vr[i] * voxAmount * distGain * 6.0f;
            }
        }
    }

    struct DoubleVoice
    {
        juce::Random rng;
        float drift = 0.0f, target = 0.0f;
        int count = 0;
        Biquad tone;
    };
    struct ChoirCopy
    {
        juce::Random rng;
        float drift = 0.0f, target = 0.0f, wander = 0.0f, wanderTarget = 0.0f;
        int count = 0;
        Biquad tone;
    };

    double sr = 48000.0;
    Settings settings;
    int lastKey = -1, lastScale = -1;
    sattari::dsp::LivePitchTracker tracker;
    bool trackOn = false, voxOn = false;   // analysis runs only for the paths that need it
    sattari::dsp::VoxAnalyzer vox;
    std::vector<sattari::dsp::VoxAnalyzer::Frame> voxFrames;
    std::array<sattari::dsp::ExtremePitchShifter, 4> harmonyShift, choirShift;
    std::array<sattari::dsp::ExtremePitchShifter, 2> wideShift;
    std::array<sattari::dsp::VoxSynthEngine, 4> voxVoices;
    sattari::dsp::VocoderBank vocoderL, vocoderR;
    DelayLine leadHistory;
    std::array<DelayLine, 4> harmonyDelay, choirDelay;
    std::array<DelayLine, 2> wideDelay;
    std::array<Biquad, 4> wideHp;
    std::array<DoubleVoice, 4> doubles;
    std::array<ChoirCopy, 12> copies;
    juce::Random humanRng;
    std::array<float, 4> harmonyDrift {}, harmonyDriftTarget {};
    std::array<int, 4> harmonyNotes {}, choirNotes {};
    int gridPos = 0, leadNote = -1;
    bool voiced = false, voxVoiced = false;
    double periodSamples = 266.7;
    float leadHz = 0.0f, voxAmp = 0.0f, voxCentroid = 0.0f;
    float driftCoef = 0.0f, mixCoef = 0.0f;
    float dblGain = 0.0f, wideGain = 0.0f, harGain = 0.0f, choGain = 0.0f;
    bool dblOn = false, wideOn = false, harOn = false, choOn = false;

    static constexpr std::array<float, 4> doubleSpacing { 1.0f, 1.37f, 0.71f, 1.83f };
    static constexpr std::array<double, 4> doubleTone { 7000.0, 7000.0, 8200.0, 5600.0 };
    static constexpr std::array<float, 4> harmonyPan { -0.7f, 0.7f, -0.35f, 0.35f };
    static constexpr std::array<float, 4> harmonyTiming { 9.0f, 15.0f, 21.0f, 12.0f };

public:
    // Choir copy tone: each copy gets its own darkness (the "tonal character" variation).
    void prepareChoirTones()
    {
        static constexpr double tones[] = { 9000.0, 6500.0, 5000.0, 7500.0, 5800.0, 8200.0, 4600.0, 6900.0, 8800.0, 5400.0, 7200.0, 6100.0 };
        for (int i = 0; i < 12; ++i) copies[(size_t) i].tone.lowpass (sr, tones[i]);
    }
};
} // namespace ve
