// Loudness, true peak and master limiter conformance.
//
// Material: SYNTHETIC REFERENCE SIGNALS, generated here to the descriptions in EBU
// Tech 3341 (loudness meter conformance, cases 1-5, 9, 12 and the true-peak cases
// 15-19) and EBU Tech 3342 (loudness range, cases 1-4). Generated tones are the
// correct material for meter conformance: the expected answers are defined
// exactly by the standard. They say nothing about how music sounds.
//
// Tolerances are the documents': +/-0.1 LU for M, S and I; +/-1 LU for LRA;
// +0.2 / -0.4 dB for true peak. Every result also prints its error, so a meter
// that only scrapes through is visible.
//
// Also checked: the K-weighting coefficients at 48 kHz against the ones printed in
// ITU-R BS.1770-4; the live (threaded) meter against the offline one; and the
// master limiter: true peak never over the ceiling, latency exactly as reported,
// bit-exact pass-through below the ceiling, block-size independence.
#include "LoudnessMeter.h"
#include "LiveLoudnessMeter.h"
#include "MasterLimiter.h"
#include <iostream>
#include <string>
#include <cmath>
#include <random>
#include <thread>

using namespace stemdeck;

namespace
{
int fails = 0;
void check (bool ok, const std::string& what)
{
    std::cout << "  " << (ok ? "OK  " : "FAIL") << "  " << what << "\n";
    if (! ok) ++fails;
}
std::string num (double v, int places = 3) { return juce::String (v, places).toStdString(); }
constexpr double pi = 3.14159265358979323846;

using Buffer = juce::AudioBuffer<float>;

// Appends `secs` of a stereo sine at `dbfs` (peak), continuous phase.
struct Tone
{
    double sr; double hz = 1000.0; double phase = 0.0; bool stereo = true;
    std::vector<float> data;
    void add (double secs, double dbfs)
    {
        const double a = dbfs <= -200.0 ? 0.0 : std::pow (10.0, dbfs / 20.0);
        const auto n = (size_t) std::llround (secs * sr);
        for (size_t i = 0; i < n; ++i) { data.push_back ((float) (a * std::sin (phase))); phase += 2.0 * pi * hz / sr; }
    }
    Buffer buffer() const
    {
        Buffer b (2, (int) data.size()); b.clear();
        for (int i = 0; i < (int) data.size(); ++i) { b.setSample (0, i, data[(size_t) i]); if (stereo) b.setSample (1, i, data[(size_t) i]); }
        return b;
    }
};

// Run a buffer through a streaming analyzer, recording momentary / short-term after
// every 100 ms hop.
struct Trace { std::vector<double> m, s; LoudnessAnalyzer a; };
Trace trace (const Buffer& b, double sr)
{
    Trace t; t.a.prepare (sr);
    const int hop = (int) std::lround (0.1 * sr);
    for (int at = 0; at < b.getNumSamples(); at += hop)
    {
        const int n = juce::jmin (hop, b.getNumSamples() - at);
        const float* p[2] { b.getReadPointer (0, at), b.getReadPointer (1, at) };
        t.a.process (p, 2, n);
        t.m.push_back (t.a.momentaryLufs()); t.s.push_back (t.a.shortTermLufs());
    }
    t.a.finish();
    return t;
}

void caseI (const char* name, double sr, std::initializer_list<std::pair<double, double>> parts, double expected, double tol = 0.1)
{
    Tone t { sr }; for (auto p : parts) t.add (p.first, p.second);
    const auto r = LoudnessMeter::measure (t.buffer(), sr);
    check (std::abs (r.integratedLufs - expected) <= tol,
           std::string (name) + ": I = " + num (r.integratedLufs) + " LUFS, expected " + num (expected, 1) + " (error " + num (r.integratedLufs - expected) + ")");
}

// A steady tone, faded in and out over 50 ms. A sine switched on mid-cycle is not a
// sine: its reconstruction really does overshoot at the switch (a converter would
// play that overshoot too), which is not what these cases measure.
double truePeakOf (double sr, double hz, double phaseDeg, double dbfs)
{
    Tone t { sr, hz, phaseDeg * pi / 180.0 }; t.add (1.0, dbfs);
    auto b = t.buffer();
    const int fade = (int) (0.05 * sr), n = b.getNumSamples();
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < fade; ++i)
        {
            const float w = (float) (0.5 - 0.5 * std::cos (pi * i / fade));
            b.setSample (c, i, b.getSample (c, i) * w);
            b.setSample (c, n - 1 - i, b.getSample (c, n - 1 - i) * w);
        }
    return LoudnessMeter::measure (b, sr).truePeakDb;
}

// Pink-ish noise with loud transients: the kind of thing a limiter is for.
Buffer hardMaterial (double sr, double secs, unsigned seed)
{
    std::mt19937 rng (seed); std::normal_distribution<float> g (0.0f, 1.0f);
    const int n = (int) (sr * secs); Buffer b (2, n);
    float l = 0, r = 0;
    for (int i = 0; i < n; ++i)
    {
        l = 0.97f * l + 0.25f * g (rng); r = 0.97f * r + 0.25f * g (rng);
        const double t = i / sr;
        const float kick = (float) (1.6 * std::exp (-std::fmod (t, 0.5) * 18.0) * std::sin (2 * pi * 55.0 * std::fmod (t, 0.5)));
        const float hat = (std::fmod (t, 0.125) < 0.002) ? 1.4f * g (rng) : 0.0f;
        const float tone = (float) (0.9 * std::sin (2 * pi * 0.37 * sr * t + 0.7));     // near-Nyquist content: inter-sample peaks
        b.setSample (0, i, l + kick + hat + 0.3f * tone);
        b.setSample (1, i, r + kick - hat + 0.3f * tone);
    }
    return b;
}
} // namespace

int main()
{
    // ── K-weighting at 48 kHz = the coefficients printed in BS.1770-4 ─────────
    {
        const auto k = KWeighting::forRate (48000.0);
        const double pb[] { 1.53512485958697, -2.69169618940638, 1.19839281085285 }, pa[] { -1.69065929318241, 0.73248077421585 };
        const double ra[] { -1.99004745483398, 0.99007225036621 };
        double worst = 0.0;
        for (int i = 0; i < 3; ++i) worst = juce::jmax (worst, std::abs (k.pb[i] - pb[i]));
        for (int i = 0; i < 2; ++i) worst = juce::jmax (worst, std::abs (k.pa[i + 1] - pa[i]), std::abs (k.ra[i + 1] - ra[i]));
        check (worst < 1.0e-7 && juce::exactlyEqual (k.rb[0], 1.0) && juce::exactlyEqual (k.rb[1], -2.0) && juce::exactlyEqual (k.rb[2], 1.0),
               "K-weighting at 48 kHz matches BS.1770-4 table 1 and 2 (largest difference " + juce::String (worst, 10).toStdString() + ")");
    }

    for (double sr : { 48000.0, 44100.0 })
    {
        std::cout << "-- " << (int) sr << " Hz (synthetic reference signals, EBU Tech 3341 / 3342)\n";

        // ── Tech 3341 case 1 and 2: steady tone, M = S = I ──────────────────────
        for (double level : { -23.0, -33.0 })
        {
            Tone t { sr }; t.add (20.0, level);
            const auto tr = trace (t.buffer(), sr);
            double worst = 0.0;
            for (size_t i = 4; i < tr.m.size(); ++i) worst = juce::jmax (worst, std::abs (tr.m[i] - level));
            for (size_t i = 30; i < tr.s.size(); ++i) worst = juce::jmax (worst, std::abs (tr.s[i] - level));
            const double I = tr.a.integratedLufs();
            worst = juce::jmax (worst, std::abs (I - level));
            check (worst <= 0.1, "Tech 3341 case " + std::string (level > -30 ? "1" : "2") + ": " + num (level, 0) + " dBFS tone reads M, S, I = "
                                 + num (level, 1) + " (worst error " + num (worst) + " LU)");
        }
        // ── Cases 3-5: gating ──────────────────────────────────────────────────
        caseI ("Tech 3341 case 3", sr, { { 10, -36 }, { 60, -23 }, { 10, -36 } }, -23.0);
        caseI ("Tech 3341 case 4", sr, { { 10, -72 }, { 10, -36 }, { 60, -23 }, { 10, -36 }, { 10, -72 } }, -23.0);
        caseI ("Tech 3341 case 5", sr, { { 20, -26 }, { 20.1, -20 }, { 20, -26 } }, -23.0);

        // ── Case 9: short-term window is 3 s (1.34 s at -20 + 1.66 s at -30) ───
        {
            Tone t { sr }; for (int i = 0; i < 20; ++i) { t.add (1.34, -20); t.add (1.66, -30); }
            const auto tr = trace (t.buffer(), sr);
            double worst = 0.0;
            for (size_t i = 30; i < tr.s.size(); ++i) worst = juce::jmax (worst, std::abs (tr.s[i] + 23.0));
            check (worst <= 0.1, "Tech 3341 case 9: short-term stays at -23.0 (worst error " + num (worst) + " LU)");
        }
        // ── Case 12: momentary window is 400 ms (0.18 s at -20 + 0.22 s at -30) ─
        {
            Tone t { sr }; for (int i = 0; i < 50; ++i) { t.add (0.18, -20); t.add (0.22, -30); }
            const auto tr = trace (t.buffer(), sr);
            double worst = 0.0;
            for (size_t i = 4; i < tr.m.size(); ++i) worst = juce::jmax (worst, std::abs (tr.m[i] + 23.0));
            check (worst <= 0.1, "Tech 3341 case 12: momentary stays at -23.0 (worst error " + num (worst) + " LU)");
        }
        // ── Tech 3342 loudness range ───────────────────────────────────────────
        auto lra = [sr] (std::initializer_list<std::pair<double, double>> parts)
        { Tone t { sr }; for (auto p : parts) t.add (p.first, p.second); return LoudnessMeter::measure (t.buffer(), sr).loudnessRange; };
        const double l1 = lra ({ { 20, -20 }, { 20, -30 } }), l2 = lra ({ { 20, -20 }, { 20, -15 } }),
                     l3 = lra ({ { 20, -40 }, { 20, -20 } }), l4 = lra ({ { 20, -50 }, { 20, -35 }, { 20, -20 }, { 20, -35 }, { 20, -50 } });
        check (std::abs (l1 - 10) <= 1 && std::abs (l2 - 5) <= 1 && std::abs (l3 - 20) <= 1 && std::abs (l4 - 15) <= 1,
               "Tech 3342 cases 1-4: LRA " + num (l1, 2) + " / " + num (l2, 2) + " / " + num (l3, 2) + " / " + num (l4, 2) + " (expected 10 / 5 / 20 / 15, +/-1)");

        // ── True peak: Tech 3341 cases 15-19 (sample peak misses the crest) ─────
        struct TP { const char* name; double frac, phase, dbfs, expected; };
        for (const TP& c : { TP { "case 15, fs/4 at 0 deg", 4, 0.0, -6.0, -6.0 }, TP { "case 16, fs/4 at 45 deg", 4, 45.0, -6.0, -6.0 },
                             TP { "case 17, fs/6 at 60 deg", 6, 60.0, -6.0, -6.0 }, TP { "case 18, fs/8 at 67.5 deg", 8, 67.5, -6.0, -6.0 },
                             TP { "case 19, fs/4 at 45 deg, +3 dBTP", 4, 45.0, 3.0, 3.0 } })
        {
            const double tp = truePeakOf (sr, sr / c.frac, c.phase, c.dbfs);
            const double err = tp - c.expected;
            check (err <= 0.2 && err >= -0.4, std::string ("Tech 3341 ") + c.name + ": " + num (tp) + " dBTP (error " + num (err) + " dB)");
        }
        // Bright material: a 0 dBFS-amplitude 18 kHz tone at an awkward phase.
        {
            const double tp = truePeakOf (sr, 18000.0, 33.0, -3.0);
            check (std::abs (tp + 3.0) <= 0.1, "18 kHz tone, true peak " + num (tp) + " dBTP (expected -3.0; the old meter under-read here)");
        }
    }

    // ── Older properties, kept ─────────────────────────────────────────────────
    {
        const double SR = 48000.0;
        Tone mono { SR }; mono.stereo = false; mono.add (3.0, -14.0);
        Tone stereo { SR }; stereo.add (3.0, -14.0);
        const double dm = LoudnessMeter::measure (mono.buffer(), SR).integratedLufs, ds = LoudnessMeter::measure (stereo.buffer(), SR).integratedLufs;
        check (std::abs ((ds - dm) - 3.01) < 0.05, "stereo reads 3 LU over the same signal on one channel");
        Buffer silent (2, (int) (SR * 3.0)); silent.clear();
        check (LoudnessMeter::measure (silent, SR).integratedLufs < -100.0, "silence gates to the floor");
    }

    // ── The live (threaded) meter agrees with the offline one ──────────────────
    {
        const double SR = 48000.0;
        Tone t { SR }; t.add (5, -30); t.add (10, -18); t.add (5, -26);
        const auto b = t.buffer();
        const auto offline = LoudnessMeter::measure (b, SR);
        LiveLoudnessMeter live; live.prepare (SR, 2);
        for (int at = 0; at < b.getNumSamples(); at += 512)
        {
            const int n = juce::jmin (512, b.getNumSamples() - at);
            Buffer view (const_cast<float* const*> (b.getArrayOfReadPointers()), 2, at, n);
            while (live.pendingSamples() > 32768) std::this_thread::sleep_for (std::chrono::milliseconds (2));   // a real device paces itself
            live.push (view);
        }
        double I = -300;
        for (int i = 0; i < 1000 && std::abs (I - offline.integratedLufs) > 0.001; ++i) { std::this_thread::sleep_for (std::chrono::milliseconds (10)); I = live.getIntegratedLufs(); }
        check (std::abs (I - offline.integratedLufs) <= 0.01 && live.getDroppedSamples() == 0,
               "live meter integrated " + num (I) + " = offline " + num (offline.integratedLufs));
        live.stop();
    }

    // ── Master limiter ─────────────────────────────────────────────────────────
    for (double sr : { 44100.0, 48000.0 })
    {
        const auto in = hardMaterial (sr, 20.0, 7);
        const auto before = LoudnessMeter::measure (in, sr);
        const float ceiling = -1.0f;
        Buffer out (in);
        MasterLimiter lim; lim.prepare (sr);
        const int L = lim.getLatencySamples();
        check (L == MasterLimiter::latencyFor (sr), "limiter latency " + std::to_string (L) + " samples (" + num (L * 1000.0 / sr, 2) + " ms) at " + std::to_string ((int) sr));
        for (int at = 0; at < out.getNumSamples(); at += 512)
        {
            Buffer view (out.getArrayOfWritePointers(), 2, at, juce::jmin (512, out.getNumSamples() - at));
            lim.process (view, ceiling);
        }
        const auto after = LoudnessMeter::measure (out, sr);
        check (before.truePeakDb > 6.0, "test material is hot: true peak " + num (before.truePeakDb, 2) + " dBTP, sample peak " + num (before.samplePeakDb, 2));
        check (after.truePeakDb <= ceiling + 0.005,
               "limited true peak " + num (after.truePeakDb) + " dBTP against a " + num (ceiling, 1) + " ceiling (sample peak " + num (after.samplePeakDb) + ")");
        check (lim.clippedSamples() == 0, "guard clip never acted (" + std::to_string (lim.clippedSamples()) + " samples)");

        // Different block sizes, identical output (replay determinism).
        Buffer odd (in);
        MasterLimiter lim2; lim2.prepare (sr);
        std::mt19937 rng (3);
        for (int at = 0; at < odd.getNumSamples();)
        {
            const int n = juce::jmin ((int) (rng() % 700) + 1, odd.getNumSamples() - at);
            Buffer view (odd.getArrayOfWritePointers(), 2, at, n); lim2.process (view, ceiling); at += n;
        }
        bool same = true;
        for (int c = 0; c < 2 && same; ++c) same = std::memcmp (odd.getReadPointer (c), out.getReadPointer (c), sizeof (float) * (size_t) out.getNumSamples()) == 0;
        check (same, "output is bit-identical whatever the block sizes");

        // Below the ceiling: the input, delayed by exactly the reported latency, bit for bit.
        Buffer quiet (in); quiet.applyGain (0.05f);
        Buffer q (quiet);
        MasterLimiter lim3; lim3.prepare (sr); lim3.process (q, ceiling);
        bool exact = true;
        for (int c = 0; c < 2; ++c) for (int i = L; i < q.getNumSamples() && exact; ++i) exact = juce::exactlyEqual (q.getSample (c, i), quiet.getSample (c, i - L));
        check (exact, "below the ceiling the output is the input delayed by the reported latency, bit for bit");

        // renderTail continues exactly as the limiter would with silence coming in.
        {
            MasterLimiter a; a.prepare (sr); Buffer x (in); x.setSize (2, 9000, true);
            a.process (x, ceiling);
            Buffer tail; a.renderTail (tail, L, ceiling);
            Buffer z (2, L); z.clear(); a.process (z, ceiling);
            bool equal = true; for (int c = 0; c < 2; ++c) for (int i = 0; i < L; ++i) equal = equal && juce::exactlyEqual (tail.getSample (c, i), z.getSample (c, i));
            check (equal, "renderTail is what the limiter puts out next with silence going in");
        }
    }

    std::cout << (fails == 0 ? "LOUDNESS_OK" : "LOUDNESS_FAIL (" + std::to_string (fails) + ")") << "\n";
    return fails == 0 ? 0 : 1;
}
