// Tempo re-export: perform at 124 BPM, export at 128, and every beat must land
// on the 128 grid with the pitch unchanged. This is step 3 of the 90-second demo
// ("change master tempo 124 -> 128, everything re-times").
//
// Checks:
//   1. Control. Native mode at 128 BPM does NOT follow the grid. If it did,
//      check 2 would prove nothing.
//   2. Stretch mode at 128: onsets land on k * 60/128 s (drift <= 3 ms over 30 beats).
//   3. Pitch is preserved: the 1 kHz burst still measures ~1 kHz.
//   4. A track analysed at a different tempo (120 BPM) also lands on the 128 grid.
//   5. Deterministic: two renders are bit-identical.
//   6. The report says what happened; a track with no BPM is reported, not hidden.
//
// Material: generated tone bursts. This proves timing and pitch on clean
// transients. It says nothing about how Rubber Band sounds on real music, which
// still needs listening.
#include "SessionRenderer.h"
#include "SessionCapture.h"
#include <iostream>
#include <string>
#include <cmath>
#include <vector>
#include <limits>

using namespace stemdeck::session;

namespace
{
int fails = 0;
void check (bool ok, const std::string& what)
{
    std::cout << "  " << (ok ? "OK  " : "FAIL") << "  " << what << "\n";
    if (! ok) ++fails;
}

constexpr double SR = 48000.0;

// A burst of `hz` lasting `burstSec` at every beat of `bpm`, for `secs`.
juce::AudioBuffer<float> burstTrack (double bpm, double secs, double hz, double burstSec)
{
    const int n = (int) (SR * secs);
    juce::AudioBuffer<float> b (2, n);
    b.clear();
    const double beat = 60.0 / bpm;
    for (double t = 0.0; t < secs; t += beat)
    {
        const int s0 = (int) std::llround (t * SR);
        const int len = (int) (burstSec * SR);
        for (int i = 0; i < len && s0 + i < n; ++i)
        {
            // Short raised-cosine fade in/out, so the onset is clean but not a click.
            const double fade = juce::jmin (1.0, juce::jmin (i, len - i) / (0.002 * SR));
            const float v = (float) (0.5 * fade * std::sin (2.0 * juce::MathConstants<double>::pi * hz * i / SR));
            b.setSample (0, s0 + i, v); b.setSample (1, s0 + i, v);
        }
    }
    return b;
}

std::vector<double> onsets (const juce::AudioBuffer<float>& b, double threshold = 0.1, double holdSec = 0.2)
{
    std::vector<double> out;
    juce::int64 last = -(juce::int64) (holdSec * SR) - 1;
    for (int i = 0; i < b.getNumSamples(); ++i)
        if (std::abs (b.getSample (0, i)) > threshold && i - last > (juce::int64) (holdSec * SR))
        {
            out.push_back ((double) i / SR);
            last = i;
        }
        else if (std::abs (b.getSample (0, i)) > threshold)
            last = i;
    return out;
}

// Max |onset_k - (onset_0 + k*period)| over the first `count` onsets.
double gridError (const std::vector<double>& on, double period, int count)
{
    if ((int) on.size() < count) return 1.0e9;
    double worst = 0.0;
    for (int k = 0; k < count; ++k)
        worst = juce::jmax (worst, std::abs (on[(size_t) k] - (on[0] + k * period)));
    return worst;
}

// Zero-crossing frequency over [t0, t0 + dur).
double zcFrequency (const juce::AudioBuffer<float>& b, double t0, double dur)
{
    const int s0 = (int) (t0 * SR), s1 = juce::jmin (b.getNumSamples(), (int) ((t0 + dur) * SR));
    int crossings = 0;
    for (int i = s0 + 1; i < s1; ++i)
        if ((b.getSample (0, i - 1) < 0.0f) != (b.getSample (0, i) < 0.0f)) ++crossings;
    return crossings / (2.0 * (s1 - s0) / SR);
}

SessionModel performed (double performTempo, double trackBpm, const juce::String& id)
{
    SessionCapture cap; cap.begin (SR, performTempo);
    TrackRef t { id, "/m/" + id + ".wav", "h" + id, 30.0, trackBpm, 0.0, 0, false };
    cap.recordDeckLoad (0, t, 0.0);
    cap.recordParam (0, "fader", 1.0, 0.0);
    cap.recordTransport (0, TransportKind::play, 0.0, 0.0);
    cap.recordTransport (0, TransportKind::pause, 0.0, 32.0);
    return cap.session();
}
} // namespace

int main()
{

    if (! stemdeck::offline::available())
    {
        std::cout << "  FAIL  this build has no offline stretcher (SATTARI_STEMDECK_HAS_RUBBERBAND=0)\n";
        return 1;
    }

    const auto t124 = burstTrack (124.0, 30.0, 1000.0, 0.06);
    const auto t120 = burstTrack (120.0, 30.0, 1000.0, 0.06);
    SessionRenderer::AudioProvider provider = [&] (const juce::String& id, double& rate)
    {
        rate = SR;
        return id == "B" ? &t120 : &t124;
    };

    SessionRenderer::Options stretch;
    stretch.tempoMode = SessionRenderer::Options::TempoMode::keyLockedStretch;
    stretch.limiterCeilingDb = std::numeric_limits<double>::infinity();   // measure the raw stretch
    SessionRenderer::Options native = stretch;
    native.tempoMode = SessionRenderer::Options::TempoMode::native;

    const double grid128 = 60.0 / 128.0;
    constexpr int kBeats = 30;

    // 1. Control: native playback at 128 keeps the 124 spacing.
    {
        auto s = performed (124.0, 124.0, "A");
        s.setMasterTempo (128.0);
        const auto out = SessionRenderer::render (s, provider, native);
        const auto on = onsets (out);
        const double err = gridError (on, grid128, kBeats);
        std::cout << "  info  native @128: grid error " << err * 1000.0 << " ms over " << kBeats << " beats\n";
        check (err > 0.1, "control: native playback does NOT follow a 128 grid (so check 2 means something)");
    }

    // 2 + 3 + 5 + 6. Stretch at 128.
    {
        auto s = performed (124.0, 124.0, "A");
        s.setMasterTempo (128.0);
        SessionRenderer::Report rep;
        const auto out = SessionRenderer::render (s, provider, stretch, rep);
        const auto on = onsets (out);
        const double err = gridError (on, grid128, kBeats);
        std::cout << "  info  stretch @128: " << on.size() << " onsets, first at "
                  << (on.empty() ? -1.0 : on[0] * 1000.0) << " ms, grid error "
                  << err * 1000.0 << " ms over " << kBeats << " beats\n";
        check (err <= 0.003, "stretch @128: every beat lands on the 128 grid (<= 3 ms over 30 beats)");
        check (! on.empty() && on[0] < 0.015, "stretch @128: the first beat starts on time (< 15 ms)");

        const double hz = on.size() > 4 ? zcFrequency (out, on[4] + 0.015, 0.03) : 0.0;
        std::cout << "  info  stretched burst measures " << hz << " Hz\n";
        check (std::abs (hz - 1000.0) < 30.0, "pitch preserved: 1 kHz burst still ~1 kHz after 124->128");

        check (rep.stretchedTracks == 1 && rep.nativeTracks == 0 && ! rep.stretchUnavailable,
               "report: one track stretched, none native");

        SessionRenderer::Report rep2;
        const auto again = SessionRenderer::render (s, provider, stretch, rep2);
        bool identical = again.getNumSamples() == out.getNumSamples();
        for (int c = 0; identical && c < 2; ++c)
            for (int i = 0; identical && i < out.getNumSamples(); ++i)
                identical = out.getSample (c, i) == again.getSample (c, i);
        check (identical, "deterministic: two stretch renders are bit-identical");
    }

    // 4. A track analysed at 120 BPM also lands on the 128 grid.
    {
        auto s = performed (124.0, 120.0, "B");
        s.setMasterTempo (128.0);
        const auto out = SessionRenderer::render (s, provider, stretch);
        const auto on = onsets (out);
        const double err = gridError (on, grid128, kBeats);
        std::cout << "  info  120-BPM track @128: grid error " << err * 1000.0 << " ms\n";
        check (err <= 0.003, "a 120-BPM track lands on the 128 grid too (<= 3 ms over 30 beats)");
    }

    // 6b. No analysed BPM: played native, and the report says so.
    {
        auto s = performed (124.0, 0.0, "A");
        s.setMasterTempo (128.0);
        SessionRenderer::Report rep;
        SessionRenderer::render (s, provider, stretch, rep);
        check (rep.missingTrackBpm && rep.nativeTracks == 1 && rep.stretchedTracks == 0,
               "report: a track without an analysed BPM is flagged, not silently stretched");
    }

    // Slower too: 124 -> 118 (stretch > 1).
    {
        auto s = performed (124.0, 124.0, "A");
        s.setMasterTempo (118.0);
        const auto out = SessionRenderer::render (s, provider, stretch);
        const auto on = onsets (out);
        const double err = gridError (on, 60.0 / 118.0, kBeats);
        std::cout << "  info  stretch @118: grid error " << err * 1000.0 << " ms\n";
        check (err <= 0.003, "slower re-export 124 -> 118 lands on the 118 grid");
    }

    std::cout << (fails == 0 ? "TEMPO_REEXPORT_OK\n" : "TEMPO_REEXPORT_FAILED\n");
    return fails == 0 ? 0 : 1;
}
