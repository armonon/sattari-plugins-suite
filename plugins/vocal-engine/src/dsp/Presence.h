// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Common.h"
#include "../Params.h"
#include <array>

namespace ve
{
// Presence: cleanup high-pass, body, mud, presence and air bands, plus a split-band de-esser.
class PresenceProcessor
{
public:
    void prepare (double sampleRate)
    {
        sr = sampleRate;
        deEnv.set (sr, 1.0, 60.0);
        deBand.bandpass (sr, 6500.0, 1.5);
        deHigh.highpass (sr, 5000.0);
        cache.fill (-12345.0f);
        reset();
    }

    void reset()
    {
        for (auto* f : { &hp, &body, &mud, &pres, &air, &lp, &deBand, &deHigh }) f->reset();
        deEnv.value = 0.0f;
    }

    void set (float hpfHz, float bodyDb, float mudDb, float presDb, float airDb, float deess_, int mode)
    {
        deess = std::clamp (deess_, 0.0f, 1.0f);
        const std::array<float, 6> next { hpfHz, bodyDb, mudDb, presDb, airDb, (float) mode };
        bool changed = false;
        for (size_t i = 0; i < next.size(); ++i)
            if (std::abs (next[i] - cache[i]) > 0.01f) changed = true;
        if (! changed) return;
        cache = next;

        double hpf = hpfHz, presF = 3500.0, presG = presDb, airG = airDb, mudF = 350.0;
        lpOn = false;
        switch (mode)
        {
            case PresenceForward: presF = 4000.0; presG += 2.0; break;
            case PresenceRadio:   hpf = std::max (hpf, 320.0); presF = 2000.0; presG += 4.0; lpOn = true; lp.lowpass (sr, 5500.0); break;
            case PresenceDark:    presF = 2500.0; presG -= 2.0; airG -= 4.0; mudF = 300.0; lpOn = true; lp.lowpass (sr, 9000.0); break;
            default: lp.lowpass (sr, 9000.0); break;   // runs unheard, so Radio/Dark start primed
        }

        hp.highpass (sr, hpf);
        body.peak (sr, 200.0, 0.8, bodyDb);
        mud.peak (sr, mudF, 1.2, mudDb);
        pres.peak (sr, presF, 0.9, presG);
        air.highShelf (sr, 10000.0, airG);
    }

    void process (float* x, int n) noexcept
    {
        constexpr float deThreshold = -32.0f;
        for (int i = 0; i < n; ++i)
        {
            float v = air.process (pres.process (mud.process (body.process (hp.process (x[i])))));
            const float filtered = lp.process (v);   // always runs: its state stays primed
            if (lpOn) v = filtered;

            const float level = gainToDb (deEnv.process (std::abs (deBand.process (v))));
            const float grDb = std::min (12.0f, std::max (0.0f, level - deThreshold) * 0.75f) * deess * 1.5f;
            const float high = deHigh.process (v);
            x[i] = v - high * (1.0f - dbToGain (-grDb));
        }
    }

private:
    double sr = 48000.0;
    Biquad hp, body, mud, pres, air, lp, deBand, deHigh;
    Envelope deEnv;
    bool lpOn = false;
    float deess = 0.3f;
    std::array<float, 6> cache {};
};
} // namespace ve
