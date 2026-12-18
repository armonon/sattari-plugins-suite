// Key lock and tempo-change check on real, full-length songs. Not a listening test:
// three numbers per path that a listener's complaints usually line up with.
//   StemDeckStretchCheck <folder of songs> [max songs] [speed]
//
// Paths measured, each at `speed` (default 128/124, the demo's tempo change):
//   live    the real processor: project sync on, key lock on, project tempo raised
//   export  the offline stretcher export uses (Rubber Band R3, offline)
//   tape    plain resampling (pitch rises with tempo): the reference for "what a
//           tempo change does to transients when nothing is stretched"
// and one more through the real processor:
//   pitch   key lock on, pitch +1 semitone, tempo untouched
//
// Numbers:
//   pitch moved   long-run spectrum shift in cents. Key lock should read ~0 at a
//                 tempo change, ~100 at +1 semitone; tape reads ~54.5 at 128/124.
//   transients    correlation of the onset envelope with the source's (1.0 = every
//                 hit lands as sharp as it was). Smearing lowers it.
//   off the grid  live tempo change: how far the beat wanders from the project's
//                 grid, ms (90th percentile of 8 s windows). Shown beside the same
//                 figure for the song itself at its own tempo. At +1 semitone: how
//                 far hits drift from the untouched song.
// Songs are read from disk and never written.
#include "MainPluginProcessor.h"
#include "OfflineStretch.h"
#include "NeuralBeatEngine.h"
#include <cmath>
#include <iostream>
#include <numeric>

namespace
{
constexpr int kBlock = 512;
constexpr int kHop = 512;
using Buffer = juce::AudioBuffer<float>;
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
void set (MainPluginProcessor& p, const juce::String& id, float v)
{
    auto* q = p.parameters().getParameter (id);
    if (q == nullptr) { std::cerr << "no parameter " << id << "\n"; std::exit (2); }
    q->setValueNotifyingHost (q->convertTo0to1 (v));
}

// Level (dB) of the mono waveform in 4 ms windows, every 2 ms.
std::vector<float> attackLevels (const Buffer& b, double rate)
{
    const int hop = (int) (rate * 0.002), win = 2 * hop; std::vector<float> out;
    for (int at = 0; at + win <= b.getNumSamples(); at += hop)
    {
        double e = 1e-10; for (int i = at; i < at + win; ++i) { const double v = 0.5 * (b.getSample (0, i) + b.getSample (1, i)); e += v * v; }
        out.push_back ((float) (10.0 * std::log10 (e / win)));
    }
    return out;
}
// Median time from a beat to the nearest clear attack (a rise of 8 dB or more within
// 10 ms, the largest in +-80 ms), timed at half the rise. 999 with under 30 of them.
double attackOffsetMs (const std::vector<float>& level, double rate, const std::vector<double>& beats)
{
    const double hop = (int) (rate * 0.002); std::vector<double> off;
    for (const double beat : beats)
    {
        const int c = (int) (beat / hop); if (c < 48 || c + 48 >= (int) level.size()) continue;
        int top = -1; float rise = 8.0f;
        for (int k = c - 40; k <= c + 40; ++k) if (const float r = level[(size_t) (k + 5)] - level[(size_t) k]; r > rise) { rise = r; top = k; }
        if (top < 0) continue;
        int k = top; while (k < top + 5 && level[(size_t) k] < level[(size_t) top] + 0.5f * rise) ++k;
        off.push_back ((k * hop + hop - beat) / rate * 1000.0);   // centre of the 4 ms window
    }
    if (off.size() < 30) return 999.0;
    std::nth_element (off.begin(), off.begin() + (long) off.size() / 2, off.end());
    return off[off.size() / 2];
}

double gPlayPpq = 0.0;   // project beat at the first output sample of the last play()
struct LiveSetup { double speed = 1.0; float pitch = 0.0f; int syncMode = 0; };
// One whole song through the real processor. Returns the output and the tempo the
// app settled on (0 if it never analysed the song).
Buffer play (const juce::File& song, double rate, int length, LiveSetup s, double& bpmUsed)
{
    MainPluginProcessor p;
    p.prepareToPlay (rate, kBlock);
    p.loadDeckFileAsync (0, song, true);
    for (int i = 0; i < 1500 && p.getDeckPath (0) != song.getFullPathName(); ++i) pump (10);
    // Let the neural refinement land first, so the tempo cannot change mid-song.
    for (int i = 0; i < 24000 && p.getDeckAnalysis (0).tempoCheck == TrackAnalysis::TempoCheck::unchecked; ++i) pump (10);
    pump (200);
    bpmUsed = p.getDeckAnalysis (0).detectedBpm;
    set (p, "hostSync", 0.0f); set (p, "deckAKeyLock", 1.0f); set (p, "deckAVolume", -12.0f);
    set (p, "crossfader", 0.0f); set (p, "deckAPitch", s.pitch);
    const bool sync = std::abs (s.speed - 1.0) > 1.0e-6;
    set (p, "beatSync", sync ? 1.0f : 0.0f); set (p, "deckASync", sync ? 1.0f : 0.0f);
    if (sync) { set (p, "masterBpm", (float) (bpmUsed * s.speed)); set (p, "deckASyncMode", (float) s.syncMode); }
    pump (30);
    p.setNonRealtime (true);
    Buffer out (2, length); Buffer block (2, kBlock); juce::MidiBuffer midi;
    for (int i = 0; i < 200; ++i) { block.clear(); p.processBlock (block, midi); }
    set (p, "deckAPlay", 1.0f);
    gPlayPpq = p.getTransportSnapshot().ppqPosition;
    for (int at = 0; at < length; at += kBlock)
    {
        block.clear(); p.processBlock (block, midi);
        const int n = juce::jmin (kBlock, length - at);
        for (int c = 0; c < 2; ++c) out.copyFrom (c, at, block, c, 0, n);
        if ((at / kBlock) % 256 == 0) p.serviceDeferredActions();
    }
    return out;
}

// Plain resampling (tape speed): linear is plenty for an onset/pitch reference.
Buffer tape (const Buffer& in, double speed)
{
    const int n = (int) ((in.getNumSamples() - 2) / speed);
    Buffer out (2, n);
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < n; ++i)
        {
            const double pos = i * speed; const int k = (int) pos; const float f = (float) (pos - k);
            out.setSample (c, i, in.getSample (c, k) + f * (in.getSample (c, k + 1) - in.getSample (c, k)));
        }
    return out;
}

// Frame features: 1/3-octave band levels (dB) and spectral-flux onset envelope.
struct Features { std::vector<std::array<float, 28>> bands; std::vector<float> flux; std::vector<float> level; };
Features features (const Buffer& b, double rate)
{
    constexpr int order = 11, size = 1 << order;
    juce::dsp::FFT fft (order);
    std::vector<float> win (size), work (2 * size), prev (size / 2 + 1, 0.0f);
    for (int i = 0; i < size; ++i) win[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * i / size);
    std::array<int, 29> edge {};
    for (int k = 0; k <= 28; ++k) edge[(size_t) k] = juce::jlimit (1, size / 2, (int) std::round (50.0 * std::pow (2.0, k / 3.0) * size / rate));
    Features f;
    for (int at = 0; at + size <= b.getNumSamples(); at += kHop)
    {
        std::fill (work.begin(), work.end(), 0.0f);
        for (int i = 0; i < size; ++i) work[(size_t) i] = 0.5f * (b.getSample (0, at + i) + b.getSample (1, at + i)) * win[(size_t) i];
        fft.performFrequencyOnlyForwardTransform (work.data(), true);
        std::array<float, 28> band {}; float flux = 0, total = 0;
        for (int k = 0; k < 28; ++k)
        {
            double e = 1.0e-12;
            for (int j = edge[(size_t) k]; j < juce::jmax (edge[(size_t) k] + 1, edge[(size_t) k + 1]); ++j) e += (double) work[(size_t) j] * work[(size_t) j];
            band[(size_t) k] = (float) (10.0 * std::log10 (e)); total += (float) e;
        }
        for (int j = 1; j <= size / 2; ++j)
        {
            const float m = std::log1p (100.0f * work[(size_t) j]);
            flux += juce::jmax (0.0f, m - prev[(size_t) j]); prev[(size_t) j] = m;
        }
        f.bands.push_back (band); f.flux.push_back (flux); f.level.push_back (10.0f * std::log10 (total + 1.0e-12f));
    }
    return f;
}

// Long-run pitch: averaged fine spectrum on a 5-cent log grid, envelope removed,
// then the shift (cents) that best lines the output up with the source.
std::vector<double> chromaLine (const Buffer& b, double rate)
{
    constexpr int order = 14, size = 1 << order; constexpr int bins = 1000; // 150 Hz .. ~5.3 kHz in 5 cents
    juce::dsp::FFT fft (order);
    std::vector<float> work (2 * size); std::vector<double> sum (size / 2 + 1, 0.0);
    for (int at = 0; at + size <= b.getNumSamples(); at += size / 2)
    {
        std::fill (work.begin(), work.end(), 0.0f);
        for (int i = 0; i < size; ++i) work[(size_t) i] = 0.5f * (b.getSample (0, at + i) + b.getSample (1, at + i)) * (0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * i / size));
        fft.performFrequencyOnlyForwardTransform (work.data(), true);
        for (int j = 0; j <= size / 2; ++j) sum[(size_t) j] += (double) work[(size_t) j] * work[(size_t) j];
    }
    std::vector<double> line (bins);
    for (int i = 0; i < bins; ++i)
    {
        const double hz = 150.0 * std::pow (2.0, i * 5.0 / 1200.0), x = hz * size / rate;
        const int j = (int) x; const double fr = x - j;
        line[(size_t) i] = std::log (1.0e-9 + sum[(size_t) j] * (1 - fr) + sum[(size_t) j + 1] * fr);
    }
    std::vector<double> flat (bins);
    for (int i = 0; i < bins; ++i) { double s = 0; int n = 0; for (int k = juce::jmax (0, i - 30); k < juce::jmin (bins, i + 31); ++k) { s += line[(size_t) k]; ++n; } flat[(size_t) i] = line[(size_t) i] - s / n; }
    return flat;
}
double centsMoved (const std::vector<double>& src, const std::vector<double>& out)
{
    auto score = [&] (int shift) { double s = 0; for (int i = 60; i < (int) src.size() - 60; ++i) s += src[(size_t) i] * out[(size_t) (i + shift)]; return s; };
    int best = 0; double bs = -1e300;
    for (int sh = -50; sh <= 50; ++sh) { const double v = score (sh); if (v > bs) { bs = v; best = sh; } }
    const double a = score (best - 1), c = score (best + 1), d = a - 2 * bs + c;
    return 5.0 * (best + (std::abs (d) > 1e-12 ? 0.5 * (a - c) / d : 0.0));
}

struct Measured
{
    double cents = 0, transients = 0, timingMs = 0, spectrumDb = 0;
    // The same onset correlation along three maps from output to source time:
    //   line    one straight line through the whole song
    //   coarse  a point every 8 s, joined by straight lines
    //   dense   a point every 1 s (2 s windows), outliers dropped
    // `transients` is the dense one. `bestPerWindow` is the mean of each 2 s window's
    // own best alignment: no map at all, so it can only fall for blur or for timing
    // that wobbles inside 2 s, never because the map is off.
    double transientsLine = 0, transientsCoarse = 0, bestPerWindow = 0;
    int densePoints = 0, denseDropped = 0;
    bool ok = false;
};

// Best alignment of an output window against the source, searching `reach` frames
// either side of `guess`. Returns the source frame of the window's first output
// frame (sub-frame) and the correlation, or corr < -1 when nothing fits.
struct Fit { double sourceStart = 0, corr = -2; };
Fit alignWindow (const Features& src, const Features& out, int o, int win, double guess, double speed, int reach)
{
    Fit f; double best = -1e300; int bestLag = 0; std::vector<double> sc ((size_t) (2 * reach + 1), -1e300);
    for (int lag = -reach; lag <= reach; ++lag)
    {
        const int s0 = (int) std::round (guess) + lag; if (s0 < 0) continue;
        double xy = 0, xx = 1e-9, yy = 1e-9; bool fits = true;
        for (int i = 0; i < win; ++i)
        {
            const int si = s0 + (int) std::round (i * speed);
            if (si >= (int) src.flux.size() || o + i >= (int) out.flux.size()) { fits = false; break; }
            const double x = src.flux[(size_t) si], y = out.flux[(size_t) (o + i)]; xy += x * y; xx += x * x; yy += y * y;
        }
        if (! fits) continue;
        const double v = xy / std::sqrt (xx * yy); sc[(size_t) (lag + reach)] = v;
        if (v > best) { best = v; bestLag = lag; }
    }
    if (best < -1e299) return f;
    double frac = 0; const int k = bestLag + reach;
    if (k > 0 && k < 2 * reach && sc[(size_t) k - 1] > -1e299 && sc[(size_t) k + 1] > -1e299)
    { const double a = sc[(size_t) k - 1], c = sc[(size_t) k + 1], d = a - 2 * best + c; if (std::abs (d) > 1e-12) frac = juce::jlimit (-0.5, 0.5, 0.5 * (a - c) / d); }
    // A best lag on the edge of the search is not a peak: report it, but as an edge.
    f.sourceStart = std::round (guess) + bestLag + frac;
    f.corr = (k == 0 || k == 2 * reach) ? -1.5 : best;
    return f;
}

using Map = std::vector<std::pair<double, double>>; // output frame -> source frame, rising
double alongMap (const Map& map, double o, double icpt, double slope)
{
    if (map.size() < 2 || o <= map.front().first || o >= map.back().first) return icpt + slope * o;
    const auto hi = std::lower_bound (map.begin(), map.end(), o, [] (const auto& p, double v) { return p.first < v; });
    const auto lo = std::prev (hi);
    return lo->second + (o - lo->first) / (hi->first - lo->first) * (hi->second - lo->second);
}

// Map output frames to source frames by matching onset envelopes, then compare frame
// by frame along that map.
Measured compare (const Features& src, const Features& out, double speed, double rate, bool measureTiming)
{
    Measured r;
    const int win = (int) (8.0 * rate / kHop), reach = (int) (1.5 * rate / kHop);
    Map map;
    for (int o = win; o + win < (int) out.flux.size(); o += win)
    {
        const auto f = alignWindow (src, out, o, win, o * speed, speed, reach);
        if (f.corr < 0.2) continue; // a quiet stretch (or an edge): nothing to line up on
        map.push_back ({ (double) o, f.sourceStart });
    }
    if (map.size() < 4) return r;
    // The overall slope is known: every path here plays the song at exactly `speed`
    // on average (the project tempo is the song's tempo x speed). A least-squares line
    // through the map points was pulled off by wrong matches on songs with an
    // ambiguous onset pattern: on TAPE speed, whose true map is a straight line, it
    // read 0.29 on one song where the right line reads 0.98. So: known slope, median
    // offset, and a map point more than 0.1 s from the median of its 5 neighbours'
    // offsets is a wrong match, not timing.
    const double slope = speed;
    std::vector<double> off; for (auto& [x, y] : map) off.push_back (y - slope * x);
    {
        Map kept;
        for (size_t i = 0; i < map.size(); ++i)
        {
            std::vector<double> nb;
            for (size_t k = i >= 2 ? i - 2 : 0; k < juce::jmin (map.size(), i + 3); ++k) nb.push_back (off[k]);
            std::nth_element (nb.begin(), nb.begin() + (long) nb.size() / 2, nb.end());
            if (std::abs (off[i] - nb[nb.size() / 2]) <= 0.1 * rate / kHop) kept.push_back (map[i]);
        }
        if (kept.size() >= 4) map.swap (kept);
        off.clear(); for (auto& [x, y] : map) off.push_back (y - slope * x);
    }
    auto sorted = off; std::nth_element (sorted.begin(), sorted.begin() + (long) sorted.size() / 2, sorted.end());
    const double icpt = sorted[sorted.size() / 2];
    std::vector<double> dev; for (auto& [x, y] : map) dev.push_back (std::abs (y - (icpt + slope * x)) / slope * kHop / rate * 1000.0);
    std::sort (dev.begin(), dev.end());
    r.timingMs = measureTiming ? dev[dev.size() * 9 / 10] : 0.0;

    // Dense map: 2 s windows every 1 s, each searched +-0.15 s around the coarse map
    // (less than half a beat up to 200 BPM, so it cannot jump a beat). The 8 s map
    // joined by straight lines cannot follow a mode that changes speed every few
    // seconds on purpose; scored along it, such a mode looks blurred when it is only
    // off the measuring line.
    Map dense; double bestSum = 0; int bestCount = 0;
    {
        const int w2 = (int) (2.0 * rate / kHop), step = (int) (1.0 * rate / kHop), near = (int) (0.15 * rate / kHop);
        std::vector<double> at, res;
        for (int o = 0; o + w2 < (int) out.flux.size(); o += step)
        {
            const double centre = o + 0.5 * w2;
            const double guess = alongMap (map, centre, icpt, slope) - 0.5 * w2 * slope;
            const auto f = alignWindow (src, out, o, w2, guess, slope, near);
            if (f.corr > -1.0) { bestSum += f.corr; ++bestCount; }
            if (f.corr < 0.3) continue;
            at.push_back (centre);
            res.push_back (f.sourceStart + 0.5 * w2 * slope - alongMap (map, centre, icpt, slope));
        }
        // Outliers: a point more than 2 frames (23 ms) from the median of its 9
        // neighbours is a wrong match, not timing. Then a 3-point median.
        std::vector<char> keep (at.size(), 1);
        for (size_t i = 0; i < at.size(); ++i)
        {
            std::vector<double> nb;
            for (size_t k = i >= 4 ? i - 4 : 0; k < juce::jmin (at.size(), i + 5); ++k) nb.push_back (res[k]);
            std::nth_element (nb.begin(), nb.begin() + (long) nb.size() / 2, nb.end());
            if (std::abs (res[i] - nb[nb.size() / 2]) > 2.0) { keep[i] = 0; ++r.denseDropped; }
        }
        std::vector<double> ka, kr;
        for (size_t i = 0; i < at.size(); ++i) if (keep[i]) { ka.push_back (at[i]); kr.push_back (res[i]); }
        for (size_t i = 0; i < ka.size(); ++i)
        {
            double v = kr[i];
            if (i > 0 && i + 1 < ka.size()) { double t[3] = { kr[i - 1], kr[i], kr[i + 1] }; std::sort (t, t + 3); v = t[1]; }
            const double y = alongMap (map, ka[i], icpt, slope) + v;
            if (! dense.empty() && y <= dense.back().second) continue;
            dense.push_back ({ ka[i], y });
        }
        r.densePoints = (int) dense.size();
    }
    r.bestPerWindow = bestCount > 0 ? bestSum / bestCount : 0.0;

    double sumLevel = 0; int nLevel = 0; for (auto v : src.level) { sumLevel += v; ++nLevel; }
    const float floor = (float) (sumLevel / juce::jmax (1, nLevel)) - 30.0f;
    auto correlate = [&] (auto&& sourceFrame, bool withSpectrum)
    {
        double xy = 0, xx = 1e-9, yy = 1e-9, mean = 0; std::vector<std::array<double, 28>> d;
        for (int o = 0; o < (int) out.flux.size(); ++o)
        {
            const int s = (int) std::round (sourceFrame ((double) o)); if (s < 0 || s >= (int) src.flux.size()) continue;
            const double x = src.flux[(size_t) s], y = out.flux[(size_t) o]; xy += x * y; xx += x * x; yy += y * y;
            if (! withSpectrum || src.level[(size_t) s] < floor) continue;
            std::array<double, 28> row {}; for (int k = 0; k < 28; ++k) row[(size_t) k] = out.bands[(size_t) o][(size_t) k] - src.bands[(size_t) s][(size_t) k];
            d.push_back (row);
        }
        if (withSpectrum)
        {   // Remove each band's average offset (a level or EQ tilt is not stretching damage).
            std::array<double, 28> avg {}; for (auto& row : d) for (int k = 0; k < 28; ++k) avg[(size_t) k] += row[(size_t) k] / (double) d.size();
            for (auto& row : d) { double s = 0; for (int k = 0; k < 28; ++k) s += std::abs (row[(size_t) k] - avg[(size_t) k]); mean += s / 28.0; }
            r.spectrumDb = d.empty() ? 0.0 : mean / (double) d.size();
        }
        return xy / std::sqrt (xx * yy);
    };
    r.transientsLine   = correlate ([&] (double o) { return icpt + slope * o; }, false);
    r.transientsCoarse = correlate ([&] (double o) { return alongMap (map, o, icpt, slope); }, false);
    r.transients       = correlate ([&] (double o) { return alongMap (dense.size() >= 4 ? dense : map, o, icpt, slope); }, true);
    r.ok = true;
    return r;
}

// How far the beat wanders from a fixed grid at `bpm`, in ms (90th percentile over
// 8-second windows). Each window's onsets are folded onto one beat; the peak of that
// fold is where the window's beat sits. A song synced to the project tempo should
// keep one place; a song played at a flat speed drifts with its own timing.
double gridWander (const std::vector<float>& flux, double rate, double bpm)
{
    constexpr int bins = 96; const double beat = 60.0 / bpm; const int win = (int) (8.0 * rate / kHop);
    std::vector<double> phases;
    for (int o = 0; o + win <= (int) flux.size(); o += win)
    {
        std::array<double, bins> h {}; double total = 0;
        for (int i = o; i < o + win; ++i)
        {
            const double t = (double) i * kHop / rate, ph = t / beat - std::floor (t / beat);
            h[(size_t) juce::jlimit (0, bins - 1, (int) (ph * bins))] += flux[(size_t) i]; total += flux[(size_t) i];
        }
        if (total <= 0) continue;
        int best = 0; double bv = -1;
        for (int b = 0; b < bins; ++b) { double v = 0; for (int k = -2; k <= 2; ++k) v += h[(size_t) ((b + k + bins) % bins)]; if (v > bv) { bv = v; best = b; } }
        phases.push_back ((best + 0.5) / bins);
    }
    if (phases.size() < 3) return 0;
    double cx = 0, cy = 0; for (auto p : phases) { cx += std::cos (juce::MathConstants<double>::twoPi * p); cy += std::sin (juce::MathConstants<double>::twoPi * p); }
    const double centre = std::atan2 (cy, cx) / juce::MathConstants<double>::twoPi;
    std::vector<double> dev;
    for (auto p : phases) { double d = p - centre; d -= std::round (d); dev.push_back (std::abs (d) * beat * 1000.0); }
    std::sort (dev.begin(), dev.end());
    return dev[dev.size() * 9 / 10];
}

// Like gridWander, but graded only on 4 s windows with a clear beat (onset phase
// strength >= 0.1; ~0.03 means no beat at that tempo). A song with no clear beat
// cannot be held to a grid and says nothing about sync, so it returns -1.
double clearBeatWander (const std::vector<float>& flux, double rate, double bpm, int* clearWindows = nullptr)
{
    const double beat = 60.0 / bpm; const int win = (int) (4.0 * rate / kHop);
    std::vector<double> phases;
    for (int o = 0; o + win <= (int) flux.size(); o += win)
    {
        double cx = 0, cy = 0, tot = 0;
        for (int k = o; k < o + win; ++k)
        {
            const double ph = (double) k * kHop / rate / beat, w = flux[(size_t) k];
            cx += w * std::cos (juce::MathConstants<double>::twoPi * ph); cy += w * std::sin (juce::MathConstants<double>::twoPi * ph); tot += w;
        }
        if (tot > 0 && std::hypot (cx, cy) / tot >= 0.1) phases.push_back (std::atan2 (cy, cx) / juce::MathConstants<double>::twoPi);
    }
    if (clearWindows != nullptr) *clearWindows = (int) phases.size();
    if (phases.size() < 8) return -1.0;
    double cx = 0, cy = 0; for (auto p : phases) { cx += std::cos (juce::MathConstants<double>::twoPi * p); cy += std::sin (juce::MathConstants<double>::twoPi * p); }
    const double centre = std::atan2 (cy, cx) / juce::MathConstants<double>::twoPi;
    std::vector<double> dev;
    for (auto p : phases) { double d = p - centre; d -= std::round (d); dev.push_back (std::abs (d) * beat * 1000.0); }
    std::sort (dev.begin(), dev.end());
    return dev[dev.size() * 9 / 10];
}

// The beat grader. The old one (clearBeatWander) called a 4 s window "clear" when
// the onset envelope's phasor at the beat was >= 0.1 of its total. That skipped steady
// songs: hi-hats on the off-beats sit at phase 0.5 and cancel the phasor, and broad
// onset noise inflates the total. This one:
//   - takes the onset envelope above its own +-93 ms average (hits, not texture);
//   - calls a window clear when its beat phasor is kClearRatio times stronger than the
//     same phasor at four tempos that are no simple ratio of the beat (x0.71 x0.79
//     x1.27 x1.41): the window's own noise level, so a dense mix is not penalised and
//     a beatless one is not let in;
//   - picks the windows on the SONG at its own tempo; the output under test is then
//     read on the same stretch of music (scaled by `speed`), at the project tempo.
constexpr double kClearRatio = 3.0;
std::vector<float> hits (const std::vector<float>& flux)
{
    std::vector<float> d (flux.size());
    double run = 0; int n = 0; constexpr int h = 8;
    for (int k = 0; k < (int) flux.size() + h; ++k)
    {
        if (k < (int) flux.size()) { run += flux[(size_t) k]; ++n; }
        if (k - 2 * h - 1 >= 0) { run -= flux[(size_t) (k - 2 * h - 1)]; --n; }
        const int c = k - h; if (c < 0 || c >= (int) flux.size()) continue;
        d[(size_t) c] = juce::jmax (0.0f, flux[(size_t) c] - (float) (run / juce::jmax (1, n)));
    }
    return d;
}
struct Fold { double phase = 0, strength = 0, noise = 0; };
Fold fold (const std::vector<float>& d, double rate, double bpm, int a, int b)
{
    auto phasor = [&] (double tempo, double& phase)
    {
        const double beat = 60.0 / tempo; double cx = 0, cy = 0, tot = 1e-12;
        for (int k = juce::jmax (0, a); k < juce::jmin ((int) d.size(), b); ++k)
        {
            const double ph = (double) k * kHop / rate / beat, w = d[(size_t) k];
            cx += w * std::cos (juce::MathConstants<double>::twoPi * ph); cy += w * std::sin (juce::MathConstants<double>::twoPi * ph); tot += w;
        }
        phase = std::atan2 (cy, cx) / juce::MathConstants<double>::twoPi;
        return std::hypot (cx, cy) / tot;
    };
    Fold f; double unused = 0;
    f.strength = phasor (bpm, f.phase);
    for (double r : { 0.71, 0.79, 1.27, 1.41 }) f.noise += 0.25 * phasor (bpm * r, unused);
    return f;
}
// 90th percentile, in ms, of how far each clear window's beat sits from the song's
// average place on the grid; -1 when fewer than 8 windows are clear.
// Windows are 4 s or 8 beats, whichever is longer (at 65 BPM 4 s holds 4 beats).
// The pulse read is the beat (x1) or, when that gives more clear windows on the
// song, the half beat (x2): songs led by off-beat hats or straight eighths have a
// weak x1 phasor in every window. At x2 an error of exactly half a beat cannot be
// seen; errors up to a quarter beat read correctly. `harmonic` returns which.
double beatWander (const std::vector<float>& flux, double rate, double bpm, double speed, int* clearWindows = nullptr,
                   const std::vector<float>* songFlux = nullptr, double songBpm = 0, int* harmonic = nullptr,
                   int* slips = nullptr, int* slipWindows = nullptr, double* placeMs = nullptr)
{
    const auto d = hits (flux);
    const auto ref = songFlux != nullptr ? hits (*songFlux) : d;
    const double refBpm = songFlux != nullptr ? songBpm : bpm;
    const int win = (int) (juce::jmax (4.0, 8.0 * 60.0 / refBpm) * rate / kHop);
    std::array<std::vector<int>, 2> clear;
    for (int h = 1; h <= 2; ++h)
        for (int o = 0; o + win <= (int) ref.size(); o += win)
        {
            const auto r = fold (ref, rate, refBpm * h, o, o + win);
            if (r.strength >= kClearRatio * r.noise) clear[(size_t) h - 1].push_back (o);
        }
    const int h = clear[1].size() > clear[0].size() ? 2 : 1;
    if (harmonic != nullptr) *harmonic = h;
    std::vector<double> phases;
    for (const int o : clear[(size_t) h - 1])
    {
        if (songFlux == nullptr) { phases.push_back (fold (d, rate, bpm * h, o, o + win).phase); continue; }
        const int a = (int) std::round (o / speed), b = (int) std::round ((o + win) / speed);
        if (b > (int) d.size()) break;
        phases.push_back (fold (d, rate, bpm * h, a, b).phase);
    }
    if (clearWindows != nullptr) *clearWindows = (int) phases.size();
    // Half-beat slips, which x2 cannot see: on windows where the song's x1 beat is at
    // least 2x its noise, read the x1 phase and count windows more than a quarter
    // beat from the song's (or output's) usual place.
    if (slips != nullptr || slipWindows != nullptr)
    {
        std::vector<double> p1;
        for (int o = 0; o + win <= (int) ref.size(); o += win)
        {
            const auto r = fold (ref, rate, refBpm, o, o + win);
            if (r.strength < 2.0 * r.noise) continue;
            if (songFlux == nullptr) { p1.push_back (r.phase); continue; }
            const int a = (int) std::round (o / speed), b = (int) std::round ((o + win) / speed);
            if (b > (int) d.size()) break;
            p1.push_back (fold (d, rate, bpm, a, b).phase);
        }
        double sx = 0, sy = 0; for (auto p : p1) { sx += std::cos (juce::MathConstants<double>::twoPi * p); sy += std::sin (juce::MathConstants<double>::twoPi * p); }
        const double c1 = std::atan2 (sy, sx) / juce::MathConstants<double>::twoPi;
        int n = 0; for (auto p : p1) { double e = p - c1; e -= std::round (e); n += std::abs (e) > 0.25 ? 1 : 0; }
        if (slips != nullptr) *slips = n;
        // Where the beat sits on the project grid (output) or on a steady grid at the
        // song's tempo (song): the circular mean of those x1 phases, in ms. Frame
        // start convention, so only differences between songs mean anything.
        if (placeMs != nullptr) *placeMs = p1.empty() ? std::nan ("") : c1 * 60000.0 / bpm;
        if (slipWindows != nullptr) *slipWindows = (int) p1.size();
    }
    if (phases.size() < 8) return -1.0;
    double cx = 0, cy = 0; for (auto p : phases) { cx += std::cos (juce::MathConstants<double>::twoPi * p); cy += std::sin (juce::MathConstants<double>::twoPi * p); }
    const double centre = std::atan2 (cy, cx) / juce::MathConstants<double>::twoPi;
    std::vector<double> dev;
    for (auto p : phases) { double e = p - centre; e -= std::round (e); dev.push_back (std::abs (e) * 60.0 / (bpm * h) * 1000.0); }
    std::sort (dev.begin(), dev.end());
    return dev[dev.size() * 9 / 10];
}

struct Stats { std::vector<double> v; void add (double x) { v.push_back (x); }
    double typical() const { auto s = v; std::sort (s.begin(), s.end()); return s.empty() ? 0 : s[s.size() / 2]; }
    double worst (bool high) const { auto s = v; std::sort (s.begin(), s.end()); return s.empty() ? 0 : (high ? s.back() : s.front()); } };
struct Row { Stats cents, transients, timing, spectrum; };
void print (const char* name, const Row& r, bool timing)
{
    std::cout << "  " << name << ": pitch moved " << juce::String (r.cents.typical(), 1) << " cents (worst " << juce::String (r.cents.worst (true), 1) << " / " << juce::String (r.cents.worst (false), 1)
              << "), transients " << juce::String (r.transients.typical(), 3) << " (worst " << juce::String (r.transients.worst (false), 3) << ")"
              ;
    if (timing) std::cout << ", beat off the grid " << juce::String (r.timing.typical(), 1) << " ms (worst " << juce::String (r.timing.worst (true), 1) << ")";
    std::cout << "  [" << r.cents.v.size() << " songs]\n";
}
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 2) { std::cerr << "folder?\n"; return 2; }
    auto songs = juce::File (argv[1]).findChildFiles (juce::File::findFiles, true, "*.mp3;*.wav;*.flac;*.aif*");
    songs.sort();
    const int most = argc > 2 ? juce::String (argv[2]).getIntValue() : songs.size();
    const double speed = argc > 3 ? juce::String (argv[3]).getDoubleValue() : 128.0 / 124.0;
    if (argc > 4 && juce::String (argv[4]) == "beats")
    {   // What the app stores as the beat list, against the file.
        for (int i = 0; i < juce::jmin (most, songs.size()); ++i)
        {
            MainPluginProcessor p; p.prepareToPlay (44100.0, kBlock); p.loadDeckFileAsync (0, songs[i], true);
            for (int k = 0; k < 1500 && p.getDeckPath (0) != songs[i].getFullPathName(); ++k) pump (10);
            for (int k = 0; k < 24000 && p.getDeckAnalysis (0).tempoCheck == TrackAnalysis::TempoCheck::unchecked; ++k) pump (10);
            const auto an = p.getDeckAnalysis (0); const auto& b = an.beatGridSamples;
            std::cout << songs[i].getFileNameWithoutExtension() << " " << (an.beatSource == TrackAnalysis::Source::neural ? "[neural] " : "[dsp] ") << "check " << (int) an.tempoCheck << " ";
            {   // Beats per 8 s window (expected bpm*8/60) and their median offset from a fixed grid.
                const double per = 60.0 / an.detectedBpm * an.sampleRate, w = 8.0 * an.sampleRate;
                std::cout << "per 8 s (expect " << juce::String (an.detectedBpm * 8.0 / 60.0, 1) << "):";
                for (double t0 = 0; t0 + w <= an.durationSeconds * an.sampleRate; t0 += w)
                {
                    std::vector<double> off; for (auto x : b) if (x >= t0 && x < t0 + w) { double ph = x / per; off.push_back ((ph - std::round (ph)) * per / an.sampleRate * 1000.0); }
                    std::sort (off.begin(), off.end());
                    std::cout << " " << off.size() << "@" << (off.empty() ? 0 : juce::roundToInt (off[off.size() / 2]));
                }
                std::cout << "\n   ";
            }
            {   // What Strict sync does with this analysis: locked source position vs straight.
                const auto g = BeatSyncEngine::makeGrid (an, an.detectedBpm, 0.0f, 0.0f, BeatSyncEngine::TempoInterpretation::normal, BeatSyncEngine::SyncMode::strict);
                const double len = an.durationSeconds * an.sampleRate, bl = an.sampleRate * 60.0 / g.effectiveSourceBpm();
                const auto fr = BeatSyncEngine::describeFollow (an, an.detectedBpm);
                std::cout << "follow: " << (fr.follows ? "yes" : "NO (" + fr.reason + ")") << ", " << fr.used << "/" << fr.beats << " beats on the beat, jitter "
                          << juce::String (fr.jitterBeats * 60000.0 / an.detectedBpm, 1) << " ms, worst speed " << juce::String (fr.worstSpeed * 100.0, 2) << "%\n   ";
                std::cout << "follow map " << g.followBeat.size() << " beats; at beat:";
                for (double pb = 0; pb < len / bl; pb += len / bl / 12)
                {
                    TransportSync::Snapshot t; t.bpm = an.detectedBpm * 1.0322580645; t.hostPlaying = true; t.ppqPosition = pb;
                    const auto pl = BeatSyncEngine::makePlaybackPlan (t, g, an.sampleRate, len, true, false);
                    std::cout << " " << juce::roundToInt (pb) << ":" << juce::roundToInt ((pl.lockedSourcePositionSamples - pb * bl) / an.sampleRate * 1000.0) << "ms/x" << juce::String (pl.tempoRatio, 4);
                }
                std::cout << "\n   ";
            }
            std::cout << songs[i].getFileNameWithoutExtension() << " rate " << an.sampleRate << " bpm " << an.detectedBpm << " dur " << an.durationSeconds
                      << " beats " << b.size() << " transients " << an.transientAnchorSamples.size();
            if (b.size() > 4)
            {
                std::vector<double> g; for (size_t k = 1; k < b.size(); ++k) g.push_back (b[k] - b[k - 1]);
                auto s2 = g; std::sort (s2.begin(), s2.end());
                std::cout << " first " << b[0] << " last " << b.back() << " median gap " << s2[s2.size() / 2] << " expect " << 60.0 / an.detectedBpm * an.sampleRate
                          << " min gap " << s2.front() << " max gap " << s2.back();
                std::cout << "\n   gaps:"; for (size_t k = 0; k < std::min<size_t> (24, g.size()); ++k) std::cout << " " << juce::roundToInt (g[k]);
            }
            std::cout << std::endl;
        }
        return 0;
    }
    if (argc > 4 && juce::String (argv[4]) == "follow")
    {   // One line per song: does Strict follow its beats, and why not.
        for (int i = 0; i < juce::jmin (most, songs.size()); ++i)
        {
            MainPluginProcessor p; p.prepareToPlay (44100.0, kBlock); p.loadDeckFileAsync (0, songs[i], true);
            for (int k = 0; k < 1500 && p.getDeckPath (0) != songs[i].getFullPathName(); ++k) pump (10);
            for (int k = 0; k < 24000 && p.getDeckAnalysis (0).tempoCheck == TrackAnalysis::TempoCheck::unchecked; ++k) pump (10);
            const auto an = p.getDeckAnalysis (0); const auto fr = BeatSyncEngine::describeFollow (an, an.detectedBpm);
            std::cout << songs[i].getFileNameWithoutExtension() << " " << juce::String (an.detectedBpm, 2) << (an.beatSource == TrackAnalysis::Source::neural ? " neural " : " dsp ")
                      << (fr.follows ? "FOLLOWS" : "straight (" + fr.reason + ")") << "  on-beat " << fr.used << "/" << fr.beats
                      << " jitter " << juce::String (fr.jitterBeats * 60000.0 / juce::jmax (1.0f, an.detectedBpm), 1) << " ms worst speed " << juce::String (fr.worstSpeed * 100.0, 2) << "%" << std::endl;
        }
        return 0;
    }
    if (argc > 4 && juce::String (argv[4]) == "phases")
    {   // Beat phase per 4 s window against a fixed grid at the app's tempo, and the
        // strength of that phase (1 = every onset on one phase, ~0.2 = no beat at all).
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        for (int i = 0; i < juce::jmin (most, songs.size()); ++i)
        {
            std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (songs[i])); if (rd == nullptr) continue;
            Buffer b (2, (int) rd->lengthInSamples); rd->read (&b, 0, b.getNumSamples(), 0, true, true);
            const double rate = rd->sampleRate; const auto f = features (b, rate);
            MainPluginProcessor p; p.prepareToPlay (rate, kBlock); p.loadDeckFileAsync (0, songs[i], true);
            for (int k = 0; k < 1500 && p.getDeckPath (0) != songs[i].getFullPathName(); ++k) pump (10);
            for (int k = 0; k < 24000 && p.getDeckAnalysis (0).tempoCheck == TrackAnalysis::TempoCheck::unchecked; ++k) pump (10);
            const double bpm = p.getDeckAnalysis (0).detectedBpm, beat = 60.0 / bpm; const int win = (int) (4.0 * rate / kHop);
            std::cout << songs[i].getFileNameWithoutExtension() << " " << juce::String (bpm, 2) << ":";
            for (int o = 0; o + win <= (int) f.flux.size(); o += win)
            {
                double cx = 0, cy = 0, tot = 0;
                for (int k = o; k < o + win; ++k)
                {
                    const double ph = (double) k * kHop / rate / beat; const double w = f.flux[(size_t) k];
                    cx += w * std::cos (juce::MathConstants<double>::twoPi * ph); cy += w * std::sin (juce::MathConstants<double>::twoPi * ph); tot += w;
                }
                const double ms = std::atan2 (cy, cx) / juce::MathConstants<double>::twoPi * beat * 1000.0;
                std::cout << " " << juce::roundToInt (ms) << "/" << juce::String (tot > 0 ? std::hypot (cx, cy) / tot : 0.0, 2);
            }
            std::cout << std::endl;
        }
        return 0;
    }
    if (argc > 4 && juce::String (argv[4]) == "scan")
    {   // Which steady tempo fits each song best, against the tempo the app reads.
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        for (int i = 0; i < juce::jmin (most, songs.size()); ++i)
        {
            std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (songs[i])); if (rd == nullptr) continue;
            Buffer b (2, (int) rd->lengthInSamples); rd->read (&b, 0, b.getNumSamples(), 0, true, true);
            const auto f = features (b, rd->sampleRate);
            MainPluginProcessor p; p.prepareToPlay (rd->sampleRate, kBlock); p.loadDeckFileAsync (0, songs[i], true);
            for (int k = 0; k < 1500 && p.getDeckPath (0) != songs[i].getFullPathName(); ++k) pump (10);
            for (int k = 0; k < 24000 && p.getDeckAnalysis (0).tempoCheck == TrackAnalysis::TempoCheck::unchecked; ++k) pump (10);
            const auto an = p.getDeckAnalysis (0); const double app = an.detectedBpm;
            double best = app, bw = 1e9;
            for (double t = app - 1.5; t <= app + 1.5; t += 0.005) { const double w = gridWander (f.flux, rd->sampleRate, t); if (w < bw) { bw = w; best = t; } }
            std::cout << songs[i].getFileNameWithoutExtension() << "  app " << juce::String (app, 3) << " (wander " << juce::String (gridWander (f.flux, rd->sampleRate, app), 1)
                      << " ms)  best steady " << juce::String (best, 3) << " (wander " << juce::String (bw, 1) << " ms)  tempo-curve points " << (int) an.tempoCurve.size() << std::endl;
        }
        return 0;
    }
    if (argc > 4 && juce::String (argv[4]) == "barcheck")
    {   // No labels: does the app's beat list sit on the music's hits, and does its
        // downbeat sit where the music changes? Per song:
        //  phase  where hits fall between one beat and the next (0 = on the beat,
        //         0.5 = between beats), in 16-beat stretches whose hits are clearly
        //         periodic; read on the low band (kick, 50-125 Hz) and on all bands.
        //  bar    which place in the bar the sound changes most (mean level vector
        //         of the bar after against the bar before, and beat after against
        //         beat before); 0 = the app's downbeat. Chance is 1 in beatsPerBar.
        NeuralBeatEngine beatEngine; beatEngine.loadDefaultModel();
        std::cout << "beat model " << (beatEngine.isAvailable() ? "loaded" : "MISSING") << std::endl;
        std::vector<double> attackDsp, attackNeural;
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        int n = 0, phaseOn = 0, phaseOff = 0, phaseMid = 0, phaseNone = 0, lowOn = 0, lowOff = 0, lowMid = 0, lowNone = 0;
        int barAt[2][8] {}; double chunkAgree = 0; int chunkSongs = 0; std::vector<double> onMs;
        for (int i = 0; i < juce::jmin (most, songs.size()); ++i)
        {
            std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (songs[i])); if (rd == nullptr) continue;
            Buffer b (2, (int) rd->lengthInSamples); rd->read (&b, 0, b.getNumSamples(), 0, true, true);
            const double rate = rd->sampleRate; const auto f = features (b, rate);
            // Both engines run here, fresh: the app's analysis cache would answer with
            // what an older build stored. Same choice between them as the app makes.
            auto an = TrackAnalyzer::analyze (b, rate); an.sampleRate = rate;
            const auto dspBeats = an.beatGridSamples; std::vector<double> neuralBeats; std::vector<float> barAct;
            if (const auto nb = beatEngine.detect (b, rate); nb.valid && nb.confidence >= 0.35f && nb.beatGridSamples.size() >= 4)
            {
                an.beatSource = TrackAnalysis::Source::neural; an.beatGridSamples = neuralBeats = nb.beatGridSamples;
                an.downbeatSample = nb.downbeatSample; an.beatsPerBar = nb.beatsPerBar; barAct = nb.downbeatStrength;
                if (nb.detectedBpm > 1.0f) an.detectedBpm = nb.detectedBpm;
            }
            {   // Attacks in the waveform itself, 2 ms steps, against each engine's beats.
                const auto level = attackLevels (b, rate);
                const double aDsp = attackOffsetMs (level, rate, dspBeats), aNeural = attackOffsetMs (level, rate, neuralBeats);
                if (aDsp < 900) attackDsp.push_back (aDsp); if (aNeural < 900) attackNeural.push_back (aNeural);
                if (const auto dump = juce::SystemStats::getEnvironmentVariable ("BAR_DUMP", {}); dump.isNotEmpty())
                {   // The sound around every beat: engine (d/n), band (a all, l under 150 Hz, h over
                    // 2 kHz), beat sample, then the level in dB every 2 ms from 100 ms before to 100 ms after.
                    std::unique_ptr<juce::FileOutputStream> out (juce::File (dump).getChildFile (songs[i].getFileNameWithoutExtension() + ".env").createOutputStream());
                    if (out != nullptr) { out->setPosition (0); out->truncate(); }
                    const int hop = (int) (rate * 0.002);
                    for (const char band : { 'a', 'l', 'h' })
                    {
                        Buffer part; if (band != 'a') part.makeCopyOf (b);
                        for (int c = 0; c < part.getNumChannels(); ++c)
                            for (int pass = 0; pass < 2; ++pass)   // both ways, so nothing is delayed
                            {
                                juce::IIRFilter filter;
                                filter.setCoefficients (band == 'l' ? juce::IIRCoefficients::makeLowPass (rate, 150.0) : juce::IIRCoefficients::makeHighPass (rate, 2000.0));
                                filter.processSamples (part.getWritePointer (c), part.getNumSamples());
                                part.reverse (c, 0, part.getNumSamples());
                            }
                        const auto lv = band == 'a' ? level : attackLevels (part, rate);
                        for (const char engine : { 'd', 'n' })
                            for (const double beat : engine == 'd' ? dspBeats : neuralBeats)
                            {
                                const int c = (int) (beat / hop); if (c < 50 || c + 50 >= (int) lv.size()) continue;
                                juce::String row; row << juce::String::charToString (engine) << " " << juce::String::charToString (band) << " " << juce::String (beat, 1);
                                for (int k = c - 50; k <= c + 50; ++k) row << " " << juce::roundToInt (lv[(size_t) k]);
                                if (out != nullptr) out->writeText (row + "\n", false, false, nullptr);
                            }
                    }
                }
                std::cout << "    attack after beat: DSP " << juce::String (aDsp, 1) << " ms, neural " << juce::String (aNeural, 1) << " ms (999 = too few clear attacks)\n";
            }
            const auto& bt = an.beatGridSamples;
            if (bt.size() < 40 || an.detectedBpm < 1.0f) { std::cout << songs[i].getFileNameWithoutExtension() << " too few beats\n"; continue; }
            ++n;
            // Hit envelopes: all bands (flux) and the low band (rise of 50-125 Hz level).
            const auto hAll = hits (f.flux);
            std::vector<float> lowRise (f.bands.size(), 0.0f);
            for (size_t k = 1; k < f.bands.size(); ++k)
            {
                double now = 0, before = 0;
                for (int q = 0; q < 4; ++q) { now += std::pow (10.0, f.bands[k][(size_t) q] / 10.0); before += std::pow (10.0, f.bands[k - 1][(size_t) q] / 10.0); }
                lowRise[k] = (float) juce::jmax (0.0, 10.0 * std::log10 ((now + 1e-9) / (before + 1e-9)));
            }
            const auto hLow = hits (lowRise);
            const double centre = 1024.0;   // a frame's hits belong to its window centre
            auto frameOf = [&] (double sample) { return (int) std::floor ((sample - centre) / kHop); };
            // Phase of hits against the beat list, per 16-beat stretch.
            auto phases = [&] (const std::vector<float>& h, int& on, int& off, int& mid, int& none, std::vector<double>* ms)
            {
                int songOn = 0, songOff = 0, songMid = 0, clear = 0; std::vector<double> songMs;
                for (size_t s0 = 0; s0 + 17 < bt.size(); s0 += 16)
                {
                    double cx = 0, cy = 0, tot = 1e-12;
                    for (size_t j = s0; j < s0 + 16; ++j)
                        for (int k = juce::jmax (0, frameOf (bt[j])); k < juce::jmin ((int) h.size(), frameOf (bt[j + 1])); ++k)
                        {
                            const double u = (k * kHop + centre - bt[j]) / (bt[j + 1] - bt[j]);
                            cx += h[(size_t) k] * std::cos (juce::MathConstants<double>::twoPi * u);
                            cy += h[(size_t) k] * std::sin (juce::MathConstants<double>::twoPi * u); tot += h[(size_t) k];
                        }
                    const auto fo = fold (h, rate, an.detectedBpm, frameOf (bt[s0]), frameOf (bt[s0 + 16]));
                    if (fo.strength < kClearRatio * fo.noise) continue;
                    ++clear;
                    const double ph = std::atan2 (cy, cx) / juce::MathConstants<double>::twoPi;   // -0.5..0.5
                    if (std::abs (ph) <= 0.1) { ++songOn; songMs.push_back (ph * 60000.0 / an.detectedBpm); }
                    else if (std::abs (ph) >= 0.4) ++songOff; else ++songMid;
                }
                if (clear == 0) { ++none; return std::string ("no clear stretch"); }
                // A song counts by where most of its clear stretches sit.
                if (songOn * 2 > clear) ++on; else if (songOff * 2 > clear) ++off; else ++mid;
                if (ms != nullptr) for (auto x : songMs) ms->push_back (x);
                std::sort (songMs.begin(), songMs.end());
                return std::to_string (songOn) + " on / " + std::to_string (songOff) + " off / " + std::to_string (songMid) + " between of " + std::to_string (clear)
                     + (songMs.empty() ? std::string() : ", on-beat median " + std::to_string ((int) std::lround (songMs[songMs.size() / 2])) + " ms");
            };
            const auto pa = phases (hAll, phaseOn, phaseOff, phaseMid, phaseNone, &onMs);
            const auto pl = phases (hLow, lowOn, lowOff, lowMid, lowNone, nullptr);
            // Downbeat: level-vector change at each beat, folded by place in the bar.
            const int m = juce::jlimit (2, 8, an.beatsPerBar);
            size_t d0 = 0; { double best = 1e18; for (size_t j = 0; j < bt.size(); ++j) if (std::abs (bt[j] - an.downbeatSample) < best) { best = std::abs (bt[j] - an.downbeatSample); d0 = j; } }
            auto meanBands = [&] (double a, double z, std::array<double, 28>& out)
            {
                out.fill (0.0); int c = 0;
                for (int k = juce::jmax (0, frameOf (a)); k < juce::jmin ((int) f.bands.size(), frameOf (z)); ++k, ++c)
                    for (int q = 0; q < 28; ++q) out[(size_t) q] += f.bands[(size_t) k][(size_t) q];
                if (c > 0) for (auto& x : out) x /= c;
                return c > 0;
            };
            if (const auto dump = juce::SystemStats::getEnvironmentVariable ("BAR_DUMP", {}); dump.isNotEmpty())
            {   // One row per beat: sample, model downbeat, change over 4 beats, over 1 beat, over 3 beats, kick rise, loudness.
                juce::String rows; rows << "# bpm " << an.detectedBpm << " rate " << rate << " meter " << m << " downbeat " << (int) d0 << " neural " << (an.beatSource == TrackAnalysis::Source::neural ? 1 : 0) << "\n";
                for (size_t j = 0; j < bt.size(); ++j)
                {
                    rows << juce::String (bt[j], 1) << " " << juce::String (j < barAct.size() ? barAct[j] : 0.0f, 4);
                    for (const size_t span : { (size_t) 4, (size_t) 1, (size_t) 3 })
                    {
                        std::array<double, 28> before {}, after {}; double d = -1.0;
                        if (j >= span && j + span < bt.size() && meanBands (bt[j - span], bt[j], before) && meanBands (bt[j], bt[j + span], after))
                        { d = 0; for (int q = 0; q < 28; ++q) d += (after[(size_t) q] - before[(size_t) q]) * (after[(size_t) q] - before[(size_t) q]); d = std::sqrt (d); }
                        rows << " " << juce::String (d, 3);
                    }
                    float kick = 0, loud = -120; const int c = frameOf (bt[j]);
                    for (int k = juce::jmax (0, c - 3); k < juce::jmin ((int) lowRise.size(), c + 5); ++k) { kick = juce::jmax (kick, lowRise[(size_t) k]); loud = juce::jmax (loud, f.level[(size_t) k]); }
                    rows << " " << juce::String (kick, 2) << " " << juce::String (loud, 2) << "\n";
                }
                juce::File (dump).getChildFile (songs[i].getFileNameWithoutExtension() + ".txt").replaceWithText (rows);
            }
            std::string bars;
            for (int scale = 0; scale < 2; ++scale)
            {
                const int span = scale == 0 ? m : 1;   // bar against bar, or beat against beat
                std::vector<double> sum ((size_t) m, 0.0); std::vector<int> cnt ((size_t) m, 0);
                std::vector<std::vector<double>> perChunk;   // novelty per place, per 8-bar chunk
                for (size_t j = (size_t) span; j + (size_t) span < bt.size(); ++j)
                {
                    std::array<double, 28> before {}, after {};
                    if (! meanBands (bt[j - (size_t) span], bt[j], before) || ! meanBands (bt[j], bt[j + (size_t) span], after)) continue;
                    double d = 0; for (int q = 0; q < 28; ++q) d += (after[(size_t) q] - before[(size_t) q]) * (after[(size_t) q] - before[(size_t) q]);
                    d = std::sqrt (d);
                    const int place = (int) ((((long) j - (long) d0) % m + m) % m);
                    sum[(size_t) place] += d; ++cnt[(size_t) place];
                    const size_t chunk = j / (size_t) (8 * m);
                    if (perChunk.size() <= chunk) perChunk.resize (chunk + 1, std::vector<double> ((size_t) m, 0.0));
                    perChunk[chunk][(size_t) place] += d;
                }
                int top = 0; for (int q = 1; q < m; ++q) if (sum[(size_t) q] / juce::jmax (1, cnt[(size_t) q]) > sum[(size_t) top] / juce::jmax (1, cnt[(size_t) top])) top = q;
                ++barAt[scale][top];
                int agree = 0, chunks = 0;
                for (auto& c : perChunk) { int t = 0; for (int q = 1; q < m; ++q) if (c[(size_t) q] > c[(size_t) t]) t = q; ++chunks; if (t == 0) ++agree; }
                if (scale == 0 && chunks > 0) { chunkAgree += (double) agree / chunks; ++chunkSongs; }
                bars += std::string (scale == 0 ? " | bar-change peak at " : " | beat-change peak at ") + std::to_string (top) + " (8-bar chunks at 0: " + std::to_string (agree) + "/" + std::to_string (chunks) + ")";
            }
            std::cout << songs[i].getFileNameWithoutExtension() << " " << juce::String (an.detectedBpm, 2) << " meter " << m << (an.beatSource == TrackAnalysis::Source::neural ? " neural" : " dsp")
                      << " | hits: " << pa << " | kick: " << pl << bars << std::endl;
        }
        std::sort (onMs.begin(), onMs.end());
        for (auto* v : { &attackDsp, &attackNeural })
        {
            std::sort (v->begin(), v->end());
            if (! v->empty()) std::cout << "  attack after beat, " << (v == &attackDsp ? "DSP" : "neural") << ": median " << juce::String ((*v)[v->size() / 2], 1) << " ms, 10-90% "
                << juce::String ((*v)[v->size() / 10], 1) << " .. " << juce::String ((*v)[v->size() * 9 / 10], 1) << " ms, " << (int) v->size() << " songs\n";
        }
        std::cout << "songs " << n << "\n  beat phase, all hits: mostly on the beat " << phaseOn << ", mostly off (half a beat) " << phaseOff << ", mixed/between " << phaseMid << ", no clear stretch " << phaseNone
                  << (onMs.empty() ? std::string() : "; on-beat stretches median " + juce::String (onMs[onMs.size() / 2], 1).toStdString() + " ms, 10-90% " + juce::String (onMs[onMs.size() / 10], 1).toStdString() + " .. " + juce::String (onMs[onMs.size() * 9 / 10], 1).toStdString() + " ms")
                  << "\n  beat phase, kick band: on " << lowOn << ", off " << lowOff << ", mixed " << lowMid << ", no clear stretch " << lowNone << "\n";
        for (int scale = 0; scale < 2; ++scale)
        {
            std::cout << (scale == 0 ? "  bar-change peak at place:" : "  beat-change peak at place:");
            for (int q = 0; q < 8; ++q) if (barAt[scale][q] > 0) std::cout << " " << q << "=" << barAt[scale][q];
            std::cout << "\n";
        }
        std::cout << "  8-bar chunks whose bar-change peak is the app's downbeat: " << juce::String (chunkSongs > 0 ? 100.0 * chunkAgree / chunkSongs : 0.0, 1) << "% (song average)\n";
        return 0;
    }
    if (argc > 4 && juce::String (argv[4]) == "grade")
    {   // Which songs each beat grader can grade, and what each says about the song itself.
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        int oldN = 0, newN = 0;
        for (int i = 0; i < juce::jmin (most, songs.size()); ++i)
        {
            std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (songs[i])); if (rd == nullptr || rd->lengthInSamples < 480000) continue;
            Buffer b (2, (int) rd->lengthInSamples); rd->read (&b, 0, b.getNumSamples(), 0, true, true);
            const double rate = rd->sampleRate; const auto f = features (b, rate);
            MainPluginProcessor p; p.prepareToPlay (rate, kBlock); p.loadDeckFileAsync (0, songs[i], true);
            for (int k = 0; k < 1500 && p.getDeckPath (0) != songs[i].getFullPathName(); ++k) pump (10);
            for (int k = 0; k < 24000 && p.getDeckAnalysis (0).tempoCheck == TrackAnalysis::TempoCheck::unchecked; ++k) pump (10);
            const double bpm = p.getDeckAnalysis (0).detectedBpm;
            int oc = 0, nc = 0, hm = 1; const double ow = clearBeatWander (f.flux, rate, bpm, &oc), nw = beatWander (f.flux, rate, bpm, 1.0, &nc, nullptr, 0, &hm);
            oldN += ow >= 0; newN += nw >= 0;
            const auto d = hits (f.flux); const int win = (int) (4.0 * rate / kHop); juce::String ratios;
            int total = 0; for (int o = 0; o + win <= (int) d.size(); o += win, ++total) { const auto r = fold (d, rate, bpm, o, o + win); ratios << " " << juce::String (r.strength / juce::jmax (1e-9, r.noise), 1); }
            std::cout << songs[i].getFileNameWithoutExtension() << " " << juce::String (bpm, 2) << "  old: " << oc << "/" << total << " clear, " << (ow < 0 ? juce::String ("skipped") : juce::String (ow, 1) + " ms")
                      << "  new (x" << hm << "): " << nc << " clear, " << (nw < 0 ? juce::String ("skipped") : juce::String (nw, 1) + " ms") << "\n   ratio per window:" << ratios << std::endl;
        }
        std::cout << "graded: old " << oldN << ", new " << newN << "\n";
        return 0;
    }
    if (argc > 4 && juce::String (argv[4]) == "measure")
    {   // The sharpness measure itself, on paths that hold one speed: tape and export.
        // The three maps should agree here; if the dense one reads lower, it is the
        // measure that is wrong, not the stretch.
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::array<Stats, 8> st;
        for (int i = 0; i < juce::jmin (most, songs.size()); ++i)
        {
            std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (songs[i])); if (rd == nullptr || rd->lengthInSamples < 480000) continue;
            Buffer b (2, (int) rd->lengthInSamples); rd->read (&b, 0, b.getNumSamples(), 0, true, true);
            const double rate = rd->sampleRate; const auto f = features (b, rate);
            juce::String line = songs[i].getFileNameWithoutExtension();
            for (int k = 0; k < 2; ++k)
            {
                Buffer o; if (k == 0) o = tape (b, speed); else { if (! stemdeck::offline::available()) break; stemdeck::offline::stretch (b, rate, 1.0 / speed, o); }
                const auto r = compare (f, features (o, rate), speed, rate, false);
                st[(size_t) (4 * k)].add (r.transientsLine); st[(size_t) (4 * k + 1)].add (r.transientsCoarse); st[(size_t) (4 * k + 2)].add (r.transients); st[(size_t) (4 * k + 3)].add (r.bestPerWindow);
                line << (k == 0 ? "  tape" : "  export") << " line " << juce::String (r.transientsLine, 3) << " 8s " << juce::String (r.transientsCoarse, 3)
                     << " dense " << juce::String (r.transients, 3) << " (" << r.densePoints << " pts, " << r.denseDropped << " dropped) best/window " << juce::String (r.bestPerWindow, 3);
            }
            std::cout << line << std::endl;
        }
        const char* path[] = { "tape", "export" };
        for (int k = 0; k < 2; ++k)
            std::cout << path[k] << ": typical line " << juce::String (st[(size_t) (4 * k)].typical(), 3) << ", 8 s map " << juce::String (st[(size_t) (4 * k + 1)].typical(), 3)
                      << ", dense map " << juce::String (st[(size_t) (4 * k + 2)].typical(), 3) << ", best per window " << juce::String (st[(size_t) (4 * k + 3)].typical(), 3)
                      << "  [" << st[(size_t) (4 * k)].v.size() << " songs]\n";
        return 0;
    }
    if (argc > 4 && juce::String (argv[4]) == "cues")
    {   // Cued in the middle of a song, Play pressed off the beat while the project runs.
        // Where do the song's own analysed beats fall on the project grid? Read from the
        // playhead (the sound follows it within 1 ms, measured separately), so this
        // grades the sync, not the beat finder. Old rule first, then the new one.
        // Args after the mode: first song, for running a few at a time.
        const int from = argc > 5 ? juce::String (argv[5]).getIntValue() : 0;
        for (int i = from; i < juce::jmin (from + most, songs.size()); ++i)
        {
            MainPluginProcessor p; constexpr double rate = 48000.0;
            p.prepareToPlay (rate, kBlock); p.loadDeckFileAsync (0, songs[i], true);
            for (int k = 0; k < 1500 && p.getDeckPath (0) != songs[i].getFullPathName(); ++k) pump (10);
            for (int k = 0; k < 24000 && p.getDeckAnalysis (0).tempoCheck == TrackAnalysis::TempoCheck::unchecked; ++k) pump (10);
            pump (200); p.serviceDeferredActions();
            const auto an = p.getDeckAnalysis (0); const auto& beats = an.beatGridSamples;
            juce::String line = songs[i].getFileNameWithoutExtension();
            if (an.detectedBpm <= 1.0f || beats.size() < 64) { std::cout << line << "  no beats" << std::endl; continue; }
            const double bpm = an.detectedBpm * speed, beatMs = 60000.0 / bpm;
            line << " " << juce::String (an.detectedBpm, 2) << (BeatSyncEngine::describeFollow (an, an.detectedBpm).follows ? " follows " : " straight");
            set (p, "hostSync", 0.0f); set (p, "deckAKeyLock", 1.0f); set (p, "beatSync", 1.0f); set (p, "deckASync", 1.0f);
            set (p, "masterBpm", (float) bpm); set (p, "deckASyncMode", 0.0f);
            pump (30); p.setNonRealtime (true);
            Buffer block (2, kBlock); juce::MidiBuffer midi;
            const auto run = [&] { block.clear(); p.processBlock (block, midi); };
            p.setPerformanceTransportPlaying (true); set (p, "deckAPlay", 0.0f); run();
            for (int rule = 0; rule < 2; ++rule)
            {
                stemdeck::events::Header h; if (rule == 1) h.reserved = stemdeck::events::kFlagLandsOnGrid | stemdeck::events::kFlagGrooveFollows;
                p.adoptStreamRules (h);
                line << (rule == 0 ? "  OLD" : "  NEW");
                int c = 0;
                for (const double place : { 0.25, 0.5, 0.7 })
                {
                    const size_t cue = (size_t) ((double) beats.size() * place);
                    set (p, "deckAPlay", 0.0f); run();
                    p.seekDeckSeconds (0, beats[cue] / an.sampleRate); p.serviceDeferredActions();
                    const double wait = p.getTransportSnapshot().ppqPosition + 8.0 + std::array<double, 3> { 0.37, 0.61, 0.18 }[(size_t) c++];
                    while (p.getTransportSnapshot().ppqPosition < wait) run();
                    set (p, "deckAPlay", 1.0f);
                    std::vector<double> off; double lastSrc = -1, lastPpq = 0; size_t next = cue;
                    for (int b = 0; b < (int) (40.0 * rate / kBlock); ++b)
                    {
                        run();
                        const double src = p.getDeckPlayheadSeconds (0) * an.sampleRate;
                        const double ppq = p.getTransportSnapshot().ppqPosition + kBlock / rate * bpm / 60.0;   // both at the block's end
                        if (lastSrc >= 0 && src > lastSrc)
                        {
                            while (next < beats.size() && beats[next] <= lastSrc) ++next;
                            for (; next < beats.size() && beats[next] <= src; ++next)
                            { const double at = lastPpq + (ppq - lastPpq) * (beats[next] - lastSrc) / (src - lastSrc); off.push_back ((at - std::round (at)) * beatMs); }
                        }
                        lastSrc = src; lastPpq = ppq;
                        if (b % 256 == 0) p.serviceDeferredActions();
                    }
                    if (off.size() < 16)
                    { line << " -(" << (int) off.size() << " beats, cue " << juce::String (beats[cue] / an.sampleRate, 1) << "s, at "
                           << juce::String (lastSrc / an.sampleRate, 1) << "s, play " << p.parameters().getRawParameterValue ("deckAPlay")->load() << ")"; continue; }
                    // How many beats are within 20 ms, and the middle one's place.
                    int in = 0; for (double o : off) in += std::abs (o) <= 20.0;
                    auto v = off; std::sort (v.begin(), v.end());
                    line << " " << juce::String (v[v.size() / 2], 1) << "ms/" << juce::String (100 * in / (int) off.size()) << "%";
                    if (rule == 0) continue;
                    // How even the analysed beats are there: the share within 20 ms of a straight
                    // line through the 16 around each. No smooth speed can place more than that.
                    int even = 0, seen = 0;
                    for (size_t b = cue; b < juce::jmin (cue + off.size(), beats.size()); ++b)
                    {
                        const size_t lo = b > 8 ? b - 8 : 0, hi = juce::jmin (lo + 17, beats.size());
                        double mx = 0, my = 0, xy = 0, xx = 0; const double k = (double) (hi - lo);
                        for (size_t j = lo; j < hi; ++j) { mx += (double) j / k; my += beats[j] / k; }
                        for (size_t j = lo; j < hi; ++j) { xy += ((double) j - mx) * (beats[j] - my); xx += ((double) j - mx) * ((double) j - mx); }
                        const double r = (beats[b] - my - xy / xx * ((double) b - mx)) / an.sampleRate * 1000.0 / speed;
                        even += std::abs (r) <= 20.0; ++seen;
                    }
                    line << "(even " << 100 * even / juce::jmax (1, seen) << "%)";
                }
            }
            std::cout << line << std::endl;
        }
        return 0;
    }
    if (argc > 4 && juce::String (argv[4]) == "modes")
    {   // Live tempo change under each sync mode: does the beat stay on the project grid,
        // and are the hits still sharp? Every song is listed; the grid figure needs a
        // beat (see beatWander), the sharpness figure does not.
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        const char* names[] = { "Strict", "Groove", "Anchor", "Strict, beat following off" };
        std::array<Stats, 4> wander, trans, transCoarse, best, cents; Stats own; int graded = 0, ungraded = 0;
        std::array<int, 4> slipCount {}, slipTotal {}; int songSlips = 0, songSlipWindows = 0;
        // STRETCH_CACHE=<folder>: keep each rendered output, so the measures can be
        // changed and re-run without playing every song again. Delete it after any
        // change to the playback code.
        const juce::String cacheDir = juce::SystemStats::getEnvironmentVariable ("STRETCH_CACHE", {});
        for (int i = 0; i < juce::jmin (most, songs.size()); ++i)
        {
            std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (songs[i])); if (rd == nullptr || rd->lengthInSamples < 480000) continue;
            Buffer b (2, (int) rd->lengthInSamples); rd->read (&b, 0, b.getNumSamples(), 0, true, true);
            const double rate = rd->sampleRate; const auto f = features (b, rate); const auto pl = chromaLine (b, rate);
            juce::String line = songs[i].getFileNameWithoutExtension(); bool first = true; double songWander = -1;
            const juce::String which = argc > 5 ? juce::String (argv[5]) : juce::String ("012");
            for (int m = 0; m < 4; ++m)
            {
                if (! which.containsChar ((juce::juce_wchar) ('0' + m))) continue;
                double bpm = 0, ppq0 = std::nan (""); Buffer o;
                const juce::File cached = cacheDir.isEmpty() ? juce::File() : juce::File (cacheDir).getChildFile (songs[i].getFileNameWithoutExtension()
                                              + "-m" + juce::String (m) + "-x" + juce::String (speed, 6) + ".flac");
                const juce::File cachedBpm = cached.withFileExtension ("bpm");
                if (cached.existsAsFile() && cachedBpm.existsAsFile())
                {
                    std::unique_ptr<juce::AudioFormatReader> cr (fm.createReaderFor (cached));
                    if (cr != nullptr) { o.setSize (2, (int) cr->lengthInSamples); cr->read (&o, 0, o.getNumSamples(), 0, true, true);
                                         const auto t = juce::StringArray::fromTokens (cachedBpm.loadFileAsString(), " ", "");
                                         bpm = t[0].getDoubleValue(); if (t.size() > 1) ppq0 = t[1].getDoubleValue(); }
                }
                if (bpm <= 1.0)
                {
                    BeatSyncEngine::strictFollowsBeats = (m != 3);
                    o = play (songs[i], rate, (int) (b.getNumSamples() / speed) - (int) rate, { speed, 0.0f, m == 3 ? 0 : m }, bpm);
                    BeatSyncEngine::strictFollowsBeats = true; ppq0 = gPlayPpq;
                    if (cached != juce::File() && bpm > 1.0)
                    {
                        // 24-bit FLAC: the onset and pitch measures do not need float, and
                        // 120 renders as 32-bit WAV would be ~12 GB.
                        cached.getParentDirectory().createDirectory(); cached.deleteFile();
                        juce::FlacAudioFormat flac;
                        if (auto stream = cached.createOutputStream())
                            if (std::unique_ptr<juce::AudioFormatWriter> w (flac.createWriterFor (stream.get(), rate, 2, 24, {}, 0)); w != nullptr)
                            { stream.release(); w->writeFromAudioSampleBuffer (o, 0, o.getNumSamples()); }
                        cachedBpm.replaceWithText (juce::String (bpm, 6) + " " + juce::String (ppq0, 9));
                    }
                }
                if (bpm <= 1.0) { line << "  no tempo"; break; }
                if (first)
                {
                    int clear = 0, hm = 1; songWander = beatWander (f.flux, rate, bpm, 1.0, &clear, nullptr, 0, &hm);
                    line << "  song " << (songWander < 0 ? juce::String ("no clear beat") : juce::String (songWander, 1) + "ms") << " (" << clear << " clear windows, x" << hm << ") at " << juce::String (bpm, 2);
                    first = false;
                    if (songWander >= 0) { own.add (songWander); ++graded; } else ++ungraded;
                    int ss = 0, sw = 0; beatWander (f.flux, rate, bpm, 1.0, nullptr, nullptr, 0, nullptr, &ss, &sw);
                    songSlips += ss; songSlipWindows += sw; line << " slips " << ss << "/" << sw;
                }
                const auto oF = features (o, rate); const auto r = compare (f, oF, speed, rate, false);
                // The output is graded on the SAME windows the song was (its beat at the
                // project tempo), so a mode cannot pick the windows it is judged on.
                int sl = 0, sw = 0;
                const double ow = beatWander (oF.flux, rate, bpm * speed, speed, nullptr, &f.flux, bpm, nullptr, &sl, &sw);
                if (songWander >= 0 && ow >= 0) wander[(size_t) m].add (ow);
                slipCount[(size_t) m] += sl; slipTotal[(size_t) m] += sw;
                trans[(size_t) m].add (r.transients); transCoarse[(size_t) m].add (r.transientsCoarse); best[(size_t) m].add (r.bestPerWindow);
                cents[(size_t) m].add (centsMoved (pl, chromaLine (o, rate)));
                line << "  " << names[m] << " " << (songWander < 0 || ow < 0 ? juce::String ("-") : juce::String (ow, 1) + "ms") << " slips " << sl << "/" << sw << " sharp " << juce::String (r.transients, 3)
                     << " (8s " << juce::String (r.transientsCoarse, 3) << ", best/window " << juce::String (r.bestPerWindow, 3) << ") " << juce::String (cents[(size_t) m].v.back(), 1) << "c";
            }
            std::cout << line << std::endl;
        }
        std::cout << "after a x" << juce::String (speed, 4) << " tempo change. Beat off the project grid: 90th pct of 4 s windows where the song has a clear beat; "
                  << graded << " songs graded, " << ungraded << " have no clear beat\n";
        std::cout << "  the songs themselves at their own tempo: typical " << juce::String (own.typical(), 1) << " ms, worst " << juce::String (own.worst (true), 1)
                  << " ms; half-beat slips " << songSlips << " of " << songSlipWindows << " windows\n";
        for (int m = 0; m < 4; ++m)
        {
            if (trans[(size_t) m].v.empty()) continue;
            std::cout << "  " << names[m] << ": half-beat slips " << slipCount[(size_t) m] << " of " << slipTotal[(size_t) m] << " windows (all songs)\n";
            int within20 = 0; for (auto v : wander[(size_t) m].v) within20 += v <= 20.0 ? 1 : 0;
            std::cout << "  " << names[m] << ": typical " << juce::String (wander[(size_t) m].typical(), 1) << " ms, worst " << juce::String (wander[(size_t) m].worst (true), 1)
                      << " ms, within 20 ms on " << within20 << "/" << wander[(size_t) m].v.size() << " graded songs; sharpness (all " << trans[(size_t) m].v.size() << " songs) "
                      << juce::String (trans[(size_t) m].typical(), 3) << " (worst " << juce::String (trans[(size_t) m].worst (false), 3) << "; 8 s map "
                      << juce::String (transCoarse[(size_t) m].typical(), 3) << ", best/window " << juce::String (best[(size_t) m].typical(), 3)
                      << "); pitch moved worst " << juce::String (cents[(size_t) m].worst (true), 1) << " cents\n";
        }
        return 0;
    }
    if (! stemdeck::offline::available()) { std::cerr << "this build has no stretcher\n"; return 2; }
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    Row live, exportRow, tapeRow, pitchRow; Stats sourceWander; double minutes = 0; int noTempo = 0;
    for (int s = 0; s < juce::jmin (most, songs.size()); ++s)
    {
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (songs[s]));
        if (reader == nullptr || reader->lengthInSamples < 480000) continue;
        Buffer song (2, (int) reader->lengthInSamples); reader->read (&song, 0, song.getNumSamples(), 0, true, true);
        const double rate = reader->sampleRate; minutes += song.getNumSamples() / rate / 60.0;
        const auto srcF = features (song, rate); const auto srcP = chromaLine (song, rate);
        const int shorter = (int) (song.getNumSamples() / speed) - (int) rate; // stop before the song runs out

        auto add = [&] (Row& row, const Measured& r, double cents) { if (! r.ok) return; row.cents.add (cents); row.transients.add (r.transients); row.timing.add (r.timingMs); row.spectrum.add (r.spectrumDb); };
        juce::String line = songs[s].getFileNameWithoutExtension() + "  ";

        { const auto t = tape (song, speed); const auto r = compare (srcF, features (t, rate), speed, rate, false); const double c = centsMoved (srcP, chromaLine (t, rate));
          add (tapeRow, r, c); line << "tape " << juce::String (c, 1) << "c " << juce::String (r.transients, 3) << " | "; }
        { Buffer st; stemdeck::offline::stretch (song, rate, 1.0 / speed, st);
          const auto r = compare (srcF, features (st, rate), speed, rate, false); const double c = centsMoved (srcP, chromaLine (st, rate));
          add (exportRow, r, c); line << "export " << juce::String (c, 1) << "c " << juce::String (r.transients, 3) << " | "; }
        { double bpm = 0; const auto o = play (songs[s], rate, shorter, { speed, 0.0f }, bpm);
          if (bpm <= 1.0f) { ++noTempo; line << "live: no tempo | "; }
          else { const auto oF = features (o, rate); auto r = compare (srcF, oF, speed, rate, true); const double c = centsMoved (srcP, chromaLine (o, rate));
                 r.timingMs = gridWander (oF.flux, rate, bpm * speed); sourceWander.add (gridWander (srcF.flux, rate, bpm));
                 add (live, r, c); line << "live " << juce::String (c, 1) << "c " << juce::String (r.transients, 3) << " off grid " << juce::String (r.timingMs, 1) << "ms (song itself " << juce::String (sourceWander.v.back(), 1) << ") at " << juce::String (bpm, 2) << " | "; } }
        { double bpm = 0; const auto o = play (songs[s], rate, song.getNumSamples() - (int) rate, { 1.0, 1.0f }, bpm);
          const auto r = compare (srcF, features (o, rate), 1.0, rate, true); const double c = centsMoved (srcP, chromaLine (o, rate));
          add (pitchRow, r, c); line << "+1 st " << juce::String (c, 1) << "c " << juce::String (r.transients, 3); }
        std::cout << line << std::endl;
    }
    std::cout << juce::String (minutes, 0) << " minutes of real music, tempo change x" << juce::String (speed, 4) << "\n";
    print ("tape (reference: no stretching)", tapeRow, false);
    print ("export stretch", exportRow, false);
    print ("live key lock, tempo change", live, true);
    print ("live key lock, +1 semitone (timing = drift from the untouched song)", pitchRow, true);
    std::cout << "  the songs themselves against a fixed grid at their own tempo: typical " << juce::String (sourceWander.typical(), 1) << " ms, worst " << juce::String (sourceWander.worst (true), 1) << " ms\n";
    if (noTempo > 0) std::cout << "  " << noTempo << " songs had no tempo and were skipped for the live tempo change\n";
    return 0;
}
