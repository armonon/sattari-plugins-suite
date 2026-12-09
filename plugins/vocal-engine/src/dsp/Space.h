// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"
#include "Reverb.h"
#include "../Params.h"

namespace ve
{
// Space: three fully wet returns, each on its own internal bus.
//   Reverb      FDN room/hall, Smart Reverb ducking while the vocal is active
//   Delay       tempo-synced ping-pong, ducked under the next line; Delay Throws re-feed the
//               last moments of a phrase when it ends, so echoes land in the gaps
//   Atmosphere  a long, dark, wide wash for drowned-out ad-libs, strongly ducked
// Distance (Depth) is applied by the caller to the dry signal; here it raises the early
// reflections and reverb level.
class SpaceProcessor
{
public:
    static constexpr int maxChunk = 64;

    struct Settings
    {
        int mode = SpaceRoom;
        float reverbSend = 0.0f, size = 0.5f, damp = 0.5f, preDelayMs = 20.0f;
        float delaySend = 0.0f, feedback = 0.3f, reverbDuck = 0.5f, delayDuck = 0.7f;
        float width = 0.85f, distance = 0.0f, throwAmount = 0.0f, atmosSend = 0.0f;
        double bpm = 120.0;
    };

    struct Returns
    {
        float revL[maxChunk], revR[maxChunk], delL[maxChunk], delR[maxChunk], atmL[maxChunk], atmR[maxChunk];
    };

    void prepare (double sampleRate)
    {
        sr = sampleRate;
        reverb.prepare (sr);
        atmos.prepare (sr);
        preDelayL.prepare ((int) (sr * 0.2) + 8);
        preDelayR.prepare ((int) (sr * 0.2) + 8);
        atmosPre.prepare ((int) (sr * 0.1) + 8);
        delayL.prepare ((int) (sr * 2.6) + 8);
        delayR.prepare ((int) (sr * 2.6) + 8);
        throwRing.prepare ((int) (sr * 1.0) + 8);
        for (auto* f : { &fbLpL, &fbLpR }) f->lowpass (sr, 4000.0);
        for (auto* f : { &fbHpL, &fbHpR }) f->highpass (sr, 200.0);
        atmosHp.highpass (sr, 300.0);
        atmosLp.lowpass (sr, 5000.0);
        delayCoef = poleCoef (sr, 80.0);
        duckCoef = poleCoef (sr, 60.0);
        reset();
    }

    void reset()
    {
        reverb.reset(); atmos.reset();
        preDelayL.reset(); preDelayR.reset(); atmosPre.reset(); delayL.reset(); delayR.reset(); throwRing.reset();
        for (auto* f : { &fbLpL, &fbLpR, &fbHpL, &fbHpR, &atmosHp, &atmosLp }) f->reset();
        delaySamples = -1.0f;
        revGain = delGain = atmGain = 1.0f;
        activeFor = 0.0;
        phraseActive = false;
        throwRemaining = throwLength = 0;
        throwStart = 0;
        throwCount = 0;
        gridPos = 0;
    }

    void setSettings (const Settings& s)
    {
        settings = s;
        FdnReverb::Settings r;
        const float size = juce::jlimit (0.0f, 1.0f, s.size);
        r.size = size;
        r.decaySeconds = 0.35f + 6.5f * std::pow (size, 1.6f);
        r.damp = juce::jlimit (0.0f, 1.0f, s.damp);
        r.width = juce::jlimit (0.0f, 1.0f, s.width);
        r.early = juce::jlimit (0.0f, 1.0f, (s.mode == SpaceRoom ? 0.45f : 0.2f) + 0.5f * s.distance);
        r.modulation = s.mode == SpaceAtmosphere ? 0.8f : 0.35f;
        r.lowCutHz = s.mode == SpaceAtmosphere ? 250.0f : 120.0f;
        reverb.set (r);

        FdnReverb::Settings a;
        a.size = 0.95f;
        a.decaySeconds = 5.0f + 4.0f * size;
        a.damp = 0.75f;
        a.width = 1.0f;
        a.early = 0.0f;
        a.modulation = 1.0f;
        a.lowCutHz = 300.0f;
        atmos.set (a);

        const double beats = s.mode == SpaceEcho ? 0.5 : s.mode == SpaceAtmosphere ? 1.0 : 0.75;
        const double bpm = std::clamp (s.bpm, 40.0, 300.0);
        targetDelay = (float) std::min (60.0 / bpm * beats * sr, sr * 2.5);
        if (delaySamples < 0.0f) delaySamples = targetDelay;
        throwLength = (int) std::min (sr * 0.9, 60.0 / bpm * 0.5 * sr);   // an eighth note of the phrase tail
    }

    int throwsFired() const { return throwCount; }

    // How long the returns can ring after the input stops, for the host's tail length: the
    // delay's feedback ring-out to -60 dB (ignoring the loop filters, so it errs long), the
    // reverb decay plus pre-delay, and the Atmosphere wash. Mirrors setSettings.
    static double tailSeconds (const Settings& s)
    {
        const double beats = s.mode == SpaceEcho ? 0.5 : s.mode == SpaceAtmosphere ? 1.0 : 0.75;
        const double delay = std::min (60.0 / std::clamp (s.bpm, 40.0, 300.0) * beats, 2.5);
        const double fb = std::clamp ((double) s.feedback, 0.0, 0.95);
        double echo = 0.0;
        if (s.delaySend > 0.0f || s.throwAmount > 0.001f)
            echo = 1.0 + delay * (fb > 0.001 ? 1.0 + std::log (1.0e-3) / std::log (fb) : 1.0);   // + up to ~0.9 s of throw
        const double size = std::clamp ((double) s.size, 0.0, 1.0);
        const double verb = s.reverbSend > 0.0f ? 0.2 + 0.35 + 6.5 * std::pow (size, 1.6) : 0.0;
        const double atmos = s.atmosSend > 0.0f ? 0.1 + 5.0 + 4.0 * size : 0.0;
        return std::max ({ echo, verb, atmos });
    }

    // Sends are stereo and already include each bus's send level; activity (0..1) drives
    // ducking and phrase detection. Fills the three returns.
    void process (const float* revInL, const float* revInR, const float* delInL, const float* delInR,
                  const float* atmInL, const float* atmInR, Returns& out, int n, float activity) noexcept
    {
        jassert (n <= maxChunk);
        const auto& s = settings;
        const int pre = std::clamp ((int) (s.preDelayMs * 0.001f * (float) sr), 0, preDelayL.mask - 1);
        const float fb = std::clamp (s.feedback, 0.0f, 0.95f);
        const float revTarget = 1.0f - std::clamp (s.reverbDuck, 0.0f, 1.0f) * activity;
        const float delTarget = 1.0f - std::clamp (s.delayDuck, 0.0f, 1.0f) * activity;
        const float atmTarget = 1.0f - 0.85f * activity;
        const float revAmount = s.reverbSend * (1.0f + 0.6f * s.distance);

        // Phrase detection for Delay Throws: a phrase is >= 250 ms of activity; it ends when
        // activity falls below 0.3, which fires one throw of the phrase's last moments.
        const double chunkSec = (double) grid / sr;
        const bool onGrid = gridPos == 0;   // calls never cross the 32-sample grid
        gridPos = (gridPos + n) % grid;
        if (! onGrid) {}
        else if (activity > 0.5f) { activeFor += chunkSec; if (activeFor >= 0.25) phraseActive = true; }
        else if (activity < 0.3f)
        {
            if (phraseActive && s.throwAmount > 0.001f && throwLength > 0)
            {
                throwRemaining = throwLength;
                // Detection trails the phrase by the analyser's release; reach back past it.
                throwStart = std::min (throwRing.mask - 1, throwLength + (int) (sr * 0.25));
                ++throwCount;
            }
            phraseActive = false;
            activeFor = 0.0;
        }

        float inL[maxChunk], inR[maxChunk];
        for (int i = 0; i < n; ++i)
        {
            preDelayL.push (revInL[i] * revAmount);
            preDelayR.push (revInR[i] * revAmount);
            inL[i] = preDelayL.read (pre);
            inR[i] = preDelayR.read (pre);
        }
        reverb.process (inL, inR, out.revL, out.revR, n);

        for (int i = 0; i < n; ++i)
        {
            atmosPre.push (atmosLp.process (atmosHp.process (0.5f * (atmInL[i] + atmInR[i]))) * s.atmosSend);
            inL[i] = atmosPre.read ((int) (sr * 0.06));
            inR[i] = atmosPre.read ((int) (sr * 0.083));
        }
        atmos.process (inL, inR, out.atmL, out.atmR, n);

        for (int i = 0; i < n; ++i)
        {
            const float mono = 0.5f * (delInL[i] + delInR[i]);
            throwRing.push (mono);
            float throwIn = 0.0f;
            if (throwRemaining > 0)
            {
                const int pos = throwLength - throwRemaining;
                const float win = std::sin (juce::MathConstants<float>::pi * (float) pos / (float) throwLength);
                throwIn = throwRing.read (throwStart) * win * s.throwAmount * 1.4f;
                --throwRemaining;
            }

            delaySamples = targetDelay + delayCoef * (delaySamples - targetDelay);
            const float readL = delayL.readFrac (delaySamples);
            const float readR = delayR.readFrac (delaySamples);
            // Ping-pong: the send enters on the left, the feedback crosses sides.
            delayL.push (mono * s.delaySend + throwIn + fbHpR.process (fbLpR.process (readR)) * fb);
            delayR.push (fbHpL.process (fbLpL.process (readL)) * fb);

            revGain = revTarget + duckCoef * (revGain - revTarget);
            delGain = delTarget + duckCoef * (delGain - delTarget);
            atmGain = atmTarget + duckCoef * (atmGain - atmTarget);
            out.revL[i] *= revGain; out.revR[i] *= revGain;
            out.delL[i] = readL * delGain; out.delR[i] = readR * delGain;
            out.atmL[i] *= atmGain; out.atmR[i] *= atmGain;
        }
    }

private:
    double sr = 48000.0;
    FdnReverb reverb, atmos;
    DelayLine preDelayL, preDelayR, atmosPre, delayL, delayR, throwRing;
    Biquad fbLpL, fbLpR, fbHpL, fbHpR, atmosHp, atmosLp;
    Settings settings;
    float delaySamples = -1.0f, targetDelay = 24000.0f, delayCoef = 0.0f;
    float revGain = 1.0f, delGain = 1.0f, atmGain = 1.0f, duckCoef = 0.0f;
    double activeFor = 0.0;
    bool phraseActive = false;
    int throwRemaining = 0, throwLength = 0, throwStart = 0, throwCount = 0;
    int gridPos = 0;
    static constexpr int grid = 32;
};
} // namespace ve
