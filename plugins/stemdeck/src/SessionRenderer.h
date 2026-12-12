#pragma once

// =============================================================================
//  SessionRenderer — render a captured SessionModel to a stereo mixdown offline
//  (build-order #11, the payoff of the session foundation).
// -----------------------------------------------------------------------------
//  Walks the deterministic SessionRender plan, advancing per-deck playheads and
//  summing the source audio under each deck's fader. Reads sources with the same
//  16-tap windowed-sinc used by the deck (Interpolation.h) — export inherits
//  high-quality resampling, which is part of why the render beats the
//  performance. Offline: no realtime constraints, no allocation discipline.
//
//  Deterministic: same session + same sources => identical output samples.
//
//  Source audio is supplied via a provider callback keyed by trackId, so this is
//  unit-testable with synthetic buffers and decoupled from file decoding.
// =============================================================================

#include "SessionRender.h"
#include "Interpolation.h"
#include "OfflineStretch.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <cmath>
#include <functional>
#include <map>

namespace stemdeck::session
{

// A minimal RBJ biquad (Direct Form I transposed) for the render-time 3-band EQ.
struct RenderBiquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    double process (double x) noexcept
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void lowpass (double f, double sr, double Q = 0.70710678)
    {
        const double w = juce::MathConstants<double>::twoPi * f / sr, c = std::cos (w), al = std::sin (w) / (2 * Q);
        const double a0 = 1 + al; b0 = (1 - c) / 2 / a0; b1 = (1 - c) / a0; b2 = b0; a1 = -2 * c / a0; a2 = (1 - al) / a0;
    }
    void highpass (double f, double sr, double Q = 0.70710678)
    {
        const double w = juce::MathConstants<double>::twoPi * f / sr, c = std::cos (w), al = std::sin (w) / (2 * Q);
        const double a0 = 1 + al; b0 = (1 + c) / 2 / a0; b1 = -(1 + c) / a0; b2 = b0; a1 = -2 * c / a0; a2 = (1 - al) / a0;
    }
};

// Three-band isolator: low (<250 Hz), mid (250..2500), high (>2500), each with a
// linear gain. One per channel per deck.
struct RenderEq
{
    RenderBiquad lpLo, hpMid, lpMid, hpHi;
    void init (double sr) { lpLo.lowpass (250.0, sr); hpMid.highpass (250.0, sr); lpMid.lowpass (2500.0, sr); hpHi.highpass (2500.0, sr); }
    double process (double x, double gLo, double gMid, double gHi) noexcept
    {
        const double lo = lpLo.process (x);
        const double mid = lpMid.process (hpMid.process (x));
        const double hi = hpHi.process (x);
        return gLo * lo + gMid * mid + gHi * hi;
    }
};

// Offline look-ahead brickwall limiter for the render master bus. Because the whole
// buffer is available, the ceiling guarantee is exact: a backward attack pass and a
// forward release pass only ever LOWER the gain below ceiling/peak, so no output
// sample can exceed the ceiling, while a signal already under the ceiling passes
// through untouched (transparent). Linked stereo (one gain for both channels).
struct RenderLimiter
{
    static void apply (juce::AudioBuffer<float>& buf, double ceilingLin,
                       int lookaheadSamples, int releaseSamples)
    {
        const int n = buf.getNumSamples();
        if (n <= 0 || buf.getNumChannels() <= 0) return;
        const int ch = buf.getNumChannels();

        std::vector<double> g ((size_t) n, 1.0);
        for (int i = 0; i < n; ++i)
        {
            double peak = 0.0;
            for (int c = 0; c < ch; ++c) peak = juce::jmax (peak, (double) std::abs (buf.getSample (c, i)));
            g[(size_t) i] = peak > ceilingLin ? ceilingLin / peak : 1.0;   // needed gain, <= 1
        }
        // Attack: ramp gain down over the look-ahead window before each dip.
        const double atk = lookaheadSamples > 0 ? 1.0 / lookaheadSamples : 1.0;
        for (int i = n - 2; i >= 0; --i) g[(size_t) i] = juce::jmin (g[(size_t) i], g[(size_t) (i + 1)] + atk);
        // Release: gain recovers no faster than the release slope. Both passes only
        // take the min, so g[i] stays <= ceiling/peak — the ceiling is guaranteed.
        const double rel = releaseSamples > 0 ? 1.0 / releaseSamples : 1.0;
        for (int i = 1; i < n; ++i) g[(size_t) i] = juce::jmin (g[(size_t) i], g[(size_t) (i - 1)] + rel);

        for (int c = 0; c < ch; ++c)
            for (int i = 0; i < n; ++i)
                buf.setSample (c, i, (float) (buf.getSample (c, i) * g[(size_t) i]));
    }
};

class SessionRenderer
{
    static constexpr bool stretchAvailable() noexcept { return stemdeck::offline::available(); }
public:
    static constexpr int kMaxDecks = 4;

    // Returns a pointer to the (caller-owned) source buffer for a trackId, and
    // reports its sample rate via `sourceRateOut`. Return nullptr if unavailable.
    using AudioProvider = std::function<const juce::AudioBuffer<float>* (const juce::String& trackId, double& sourceRateOut)>;

    struct Options
    {
        double tailBeats = 8.0;      // silence/decay rendered after the last event
        int    blockSize = 512;      // action-application granularity
        double limiterCeilingDb = -1.0;  // master brickwall ceiling; +inf disables
        double limiterLookaheadMs = 2.0;
        double limiterReleaseMs = 60.0;

        // Tempo re-export. `native` plays every source at its own rate (events
        // still re-time to the master tempo, but the audio does not follow).
        // `keyLockedStretch` time-stretches each source, offline and key-locked,
        // so its beat lands on the master grid at whatever master tempo the
        // session now has: perform at 124, export at 128. Needs the track's
        // analysed BPM (TrackRef::bpm); a track without one plays native.
        enum class TempoMode { native, keyLockedStretch };
        TempoMode tempoMode = TempoMode::native;
    };

    // What the render actually did, so export can report it honestly.
    struct Report
    {
        int  stretchedTracks = 0;          // sources time-stretched to the master tempo
        int  nativeTracks = 0;             // sources played at their own rate
        bool stretchUnavailable = false;   // stretch requested, build has no stretcher
        bool missingTrackBpm = false;      // a source had no analysed BPM (played native)
        bool tempoLaneApproximated = false;// variable tempo lane: stretched at masterTempo
    };

    static juce::AudioBuffer<float> render (const SessionModel& s, const AudioProvider& provider)
    {
        return render (s, provider, Options{});
    }

    static juce::AudioBuffer<float> render (const SessionModel& s, const AudioProvider& provider,
                                            const Options& opt)
    {
        Report ignored;
        return render (s, provider, opt, ignored);
    }

    static juce::AudioBuffer<float> render (const SessionModel& s, const AudioProvider& provider,
                                            const Options& opt, Report& report)
    {
        report = {};
        const bool stretchMode = opt.tempoMode == Options::TempoMode::keyLockedStretch;
        if (stretchMode && ! s.tempoLane.empty()) report.tempoLaneApproximated = true;
        // Stretched copies, one per (track, ratio). Deck::src points into this
        // map; std::map nodes never move, so the pointers stay valid.
        std::map<juce::String, juce::AudioBuffer<float>> stretchedCache;
        auto trackBpm = [&s] (const juce::String& id)
        {
            for (const auto& t : s.tracks) if (t.id == id) return t.bpm;
            return 0.0;
        };
        const double outRate = s.sampleRate > 0.0 ? s.sampleRate : 44100.0;

        double lastBeat = 0.0;
        for (const auto& e : s.events) lastBeat = juce::jmax (lastBeat, e.atBeat);
        const juce::int64 total = (juce::int64) std::llround (s.sampleTimeForBeat (lastBeat + opt.tailBeats));

        juce::AudioBuffer<float> out (2, (int) juce::jmax<juce::int64> (1, total));
        out.clear();

        struct Deck
        {
            const juce::AudioBuffer<float>* src = nullptr;
            double srcRate = 44100.0;
            double playhead = 0.0;   // in source samples
            bool   playing = false;
            double fader = 1.0;      // linear gain; default audible if never set
            int    cfSide = 1;       // crossfader bus: 0=A(left), 1=center, 2=B(right)
            double lowDb = 0.0, midDb = 0.0, highDb = 0.0;   // 3-band EQ, dB (0 = flat)
            bool   eqOn = false;     // engaged once any band leaves 0 dB
            RenderEq eqL, eqR;
        };
        std::array<Deck, kMaxDecks> decks {};
        for (auto& d : decks) { d.eqL.init (outRate); d.eqR.init (outRate); }

        // Master crossfader, 0=A .. 1=B, constant-power. 0.5 (center) is the
        // neutral default: a center-assigned deck is unaffected regardless.
        double crossfader = 0.5;
        const double halfPi = juce::MathConstants<double>::halfPi;

        const auto plan = SessionRender::buildPlan (s);
        size_t pi = 0;

        for (juce::int64 i = 0; i < total; ++i)
        {
            // Apply every action scheduled at or before this output sample.
            while (pi < plan.size() && (juce::int64) std::llround (plan[pi].atSample) <= i)
            {
                const auto& a = plan[pi];
                if (a.deck >= 0 && a.deck < kMaxDecks)
                {
                    auto& d = decks[(size_t) a.deck];
                    switch (a.kind)
                    {
                        case ActionKind::deckLoad:
                        {
                            d.src = provider (a.trackId, d.srcRate);
                            if (d.srcRate <= 0.0) d.srcRate = outRate;
                            d.playhead = 0.0;
                            if (d.src == nullptr) break;
                            const double bpm = trackBpm (a.trackId);
                            if (! stretchMode)                { ++report.nativeTracks; break; }
                            if (bpm <= 0.0)                   { ++report.nativeTracks; report.missingTrackBpm = true; break; }
                            if (! stretchAvailable())     { ++report.nativeTracks; report.stretchUnavailable = true; break; }
                            // The track's beat is 60/bpm s; on the master grid it must be
                            // 60/masterTempo s, so its duration scales by bpm/masterTempo.
                            const double ratio = bpm / s.masterTempo;
                            const auto key = a.trackId + "@" + juce::String (ratio, 9);
                            auto it = stretchedCache.find (key);
                            if (it == stretchedCache.end())
                            {
                                juce::AudioBuffer<float> st;
                                if (! stemdeck::offline::stretch (*d.src, d.srcRate, ratio, st))
                                { ++report.nativeTracks; report.stretchUnavailable = true; break; }
                                it = stretchedCache.emplace (key, std::move (st)).first;
                            }
                            d.src = &it->second;
                            ++report.stretchedTracks;
                            break;
                        }
                        case ActionKind::play:  d.playing = true;  break;
                        case ActionKind::pause: d.playing = false; break;
                        case ActionKind::cue:   d.playing = false; d.playhead = 0.0; break;
                        case ActionKind::seek:
                            // positionBeat = musical time into the track.
                            d.playhead = a.value * (60.0 / s.masterTempo) * d.srcRate;
                            break;
                        case ActionKind::param:
                            if (a.paramId == "fader" || a.paramId == "gain") d.fader = a.value;
                            else if (a.paramId == "cfSide")     d.cfSide = (int) a.value;
                            else if (a.paramId == "crossfader") crossfader = juce::jlimit (0.0, 1.0, a.value);
                            else if (a.paramId == "low")
                            {
                                d.lowDb = a.value;
                                d.eqOn = std::abs (d.lowDb) > 1.0e-9
                                      || std::abs (d.midDb) > 1.0e-9
                                      || std::abs (d.highDb) > 1.0e-9;
                            }
                            else if (a.paramId == "mid")
                            {
                                d.midDb = a.value;
                                d.eqOn = std::abs (d.lowDb) > 1.0e-9
                                      || std::abs (d.midDb) > 1.0e-9
                                      || std::abs (d.highDb) > 1.0e-9;
                            }
                            else if (a.paramId == "high")
                            {
                                d.highDb = a.value;
                                d.eqOn = std::abs (d.lowDb) > 1.0e-9
                                      || std::abs (d.midDb) > 1.0e-9
                                      || std::abs (d.highDb) > 1.0e-9;
                            }
                            break;
                    }
                }
                ++pi;
            }

            double l = 0.0, r = 0.0;
            for (auto& d : decks)
            {
                if (d.playing && d.src != nullptr && d.src->getNumSamples() > 1
                    && d.playhead >= 0.0 && d.playhead < (double) d.src->getNumSamples())
                {
                    // Constant-power crossfader: A rides cos, B rides sin, center flat.
                    const double cf = d.cfSide == 0 ? std::cos (crossfader * halfPi)
                                    : d.cfSide == 2 ? std::sin (crossfader * halfPi)
                                                    : 1.0;
                    const double g  = d.fader * cf;
                    double sl = stemdeck::readSinc (*d.src, 0, d.playhead);
                    double sr = stemdeck::readSinc (*d.src, d.src->getNumChannels() > 1 ? 1 : 0, d.playhead);
                    if (d.eqOn)   // 3-band isolator; bypassed at flat so neutral stays clean
                    {
                        const double gLo = juce::Decibels::decibelsToGain (d.lowDb, -100.0);
                        const double gMid = juce::Decibels::decibelsToGain (d.midDb, -100.0);
                        const double gHi = juce::Decibels::decibelsToGain (d.highDb, -100.0);
                        sl = d.eqL.process (sl, gLo, gMid, gHi);
                        sr = d.eqR.process (sr, gLo, gMid, gHi);
                    }
                    l += g * sl;
                    r += g * sr;
                }
                if (d.playing) d.playhead += d.srcRate / outRate;
            }
            out.setSample (0, (int) i, (float) l);
            out.setSample (1, (int) i, (float) r);
        }

        // Master brickwall limiter (the mix-bus limiter every exported mix needs).
        if (std::isfinite (opt.limiterCeilingDb))
            RenderLimiter::apply (out, juce::Decibels::decibelsToGain (opt.limiterCeilingDb),
                                  (int) std::round (opt.limiterLookaheadMs * 0.001 * outRate),
                                  (int) std::round (opt.limiterReleaseMs   * 0.001 * outRate));
        return out;
    }
};

} // namespace stemdeck::session
