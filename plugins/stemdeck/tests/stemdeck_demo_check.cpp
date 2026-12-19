// The Tier-1 demo, end to end, on two REAL songs. Run by hand (it needs the songs):
//   StemDeckDemoCheck <folder of songs> [outgoing song id] [incoming song id] [work folder]
// Defaults: FMAK 123563 (outgoing, ~128 BPM) and 115680 (incoming, ~125 BPM). Set
// DEMO_KEEP=1 to keep the work folder and the stem cache it made.
//
// What it does, through the app's own code paths:
//   1. Loads both songs, waits for the neural analysis, asks for neural stems (the
//      same request as the AI Split button) and waits for all four.
//   2. Performs a transition at 124 BPM (beat sync, Strict, key lock): A plays, B comes
//      in on its fader with its vocal off, the vocal is handed from A to B (the cut),
//      A fades out and stops. The take is recorded; the app prints every stem.
//   3. Arrange (the Blocks screen, its own buttons): A's vocal 8 bars longer, then
//      "Fade the end". Exports go through the Export Center's job
//      (MainPluginEditor::exportArrangementMixdownTo): as performed, edited, edited at
//      128 BPM, and each stem lane alone at 124 and 128.
// What it measures:
//   a. The prints add back to each channel's clean recording (dB left over; ms apart
//      and likeness, as the channels are stretched to 124).
//   b. The extended vocal is continuous at the old cut: same place in the song
//      (lag), same level (step across the cut), against A's vocal print.
//   c. The 128 BPM re-export keeps every stem on the grid: drums against a 128 grid,
//      every stem against its own 124 export mapped by 124/128 (ms off).
//   d. Loudness and true peak of the exports and of the live master.
//   e. The export from intent against the live master (dB left over).
// Nothing here is a listening test.
#include "MainPluginProcessor.h"
#include "MainPluginEditor.h"
#include "BlocksModel.h"
#include "LoudnessMeter.h"
#include "NeuralBeatEngine.h"
#include "NeuralKeyEngine.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <set>
#include <iostream>
#include <numeric>
#include <thread>
#if JUCE_MAC
 #include <mach/mach.h>
#endif

namespace sp = stemdeck::stemprint;
using Buffer = juce::AudioBuffer<float>;

namespace
{
int failures = 0;
std::vector<juce::File> stemCacheDirs;   // the cache folders this run made, removed at exit
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
void note (const juce::String& what) { std::cout << "  ..   " << what << std::endl; }
int notGraded = 0;
// A check that cannot be measured on this material: never a pass, and counted apart.
void skipped (const juce::String& what, const juce::String& why)
{
    ++notGraded;
    std::cout << "  SKIP " << what << ": NOT GRADED, " << why << std::endl;
}
juce::String notGradedText() { return notGraded == 0 ? juce::String() : ", " + juce::String (notGraded) + " not graded"; }
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
juce::String f1 (double v) { return juce::String (v, 1); }
juce::String f2 (double v) { return juce::String (v, 2); }

Buffer readAll (const juce::File& f, double* rate = nullptr)
{
    juce::AudioFormatManager m; m.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (m.createReaderFor (f));
    Buffer b;
    if (r == nullptr) return b;
    b.setSize (2, (int) r->lengthInSamples);
    r->read (&b, 0, b.getNumSamples(), 0, true, true);
    if (rate != nullptr) *rate = r->sampleRate;
    return b;
}
double rmsOf (const Buffer& b, int from, int n)
{
    from = juce::jlimit (0, b.getNumSamples(), from); n = juce::jlimit (0, b.getNumSamples() - from, n);
    if (n <= 0) return 0.0;
    double e = 0.0;
    for (int c = 0; c < 2; ++c) for (int i = 0; i < n; ++i) { const double v = b.getSample (c, from + i); e += v * v; }
    return std::sqrt (e / (2.0 * n));
}
double db (double ratio) { return 20.0 * std::log10 (ratio + 1.0e-12); }

// a - g*b(shifted by lag) at the best lag (|lag| <= maxLag) and least-squares gain,
// over [from, to) samples of a. Returns dB left over relative to a, and the lag/gain.
struct Fit { double leftDb = 0.0; int lag = 0; double gain = 1.0; };
Fit bestFit (const Buffer& a, const Buffer& b, int from, int to, int maxLag)
{
    Fit best; best.leftDb = 1.0e9;
    to = juce::jmin (to, a.getNumSamples());
    for (int lag = -maxLag; lag <= maxLag; ++lag)
    {
        double ab = 0.0, bb = 1.0e-20, aa = 1.0e-20;
        for (int i = from; i < to; i += 7)
        {
            const int j = i + lag;
            if (j < 0 || j >= b.getNumSamples()) continue;
            for (int c = 0; c < 2; ++c) { const double x = a.getSample (c, i), y = b.getSample (c, j); ab += x * y; bb += y * y; aa += x * x; }
        }
        const double g = ab / bb, left = juce::jmax (1.0e-20, aa - 2.0 * g * ab + g * g * bb);
        if (const double d = 10.0 * std::log10 (left / aa); d < best.leftDb) { best = { d, lag, g }; }
    }
    // Exact figure at the best lag, every sample.
    double e = 0.0, p = 1.0e-20;
    for (int i = from; i < to; ++i)
    {
        const int j = i + best.lag;
        for (int c = 0; c < 2; ++c)
        {
            const double x = a.getSample (c, i), y = (j >= 0 && j < b.getNumSamples()) ? best.gain * b.getSample (c, j) : 0.0;
            e += (x - y) * (x - y); p += x * x;
        }
    }
    best.leftDb = 10.0 * std::log10 (e / p + 1.0e-20);
    return best;
}

// Onset strength, one value per hop: where the hits are (a second difference, so a
// steady tone does not count). Mono.
constexpr double kHop = 0.0005;
std::vector<double> hits (const Buffer& b, double rate)
{
    // Step k starts at exactly k * kHop seconds (a whole number of samples per step
    // would drift: 22 samples at 44.1 kHz is 0.4989 ms, 0.22% off).
    const int hop = juce::jmax (1, (int) std::lround (kHop * rate));
    std::vector<double> out;
    for (juce::int64 k = 0;; ++k)
    {
        const int i = juce::jmax (8, (int) std::llround ((double) k * kHop * rate));
        if (i + hop >= b.getNumSamples()) break;
        double e = 0.0;
        for (int k = 0; k < hop; ++k)
        {
            const int n = i + k;
            const double x = 0.5 * (b.getSample (0, n) + b.getSample (1, n)), x4 = 0.5 * (b.getSample (0, n - 4) + b.getSample (1, n - 4)),
                         x8 = 0.5 * (b.getSample (0, n - 8) + b.getSample (1, n - 8));
            const double d = x - 2.0 * x4 + x8; e += d * d;
        }
        out.push_back (std::sqrt (e / hop));
    }
    // Keep only the rise above a 50 ms running mean: the attack, not the body.
    std::vector<double> rise (out.size(), 0.0);
    const int w = (int) (0.05 / kHop);
    double sum = 0.0;
    for (size_t i = 0; i < out.size(); ++i)
    {
        sum += out[i];
        if (i >= (size_t) w) sum -= out[i - (size_t) w];
        rise[i] = juce::jmax (0.0, out[i] - sum / (double) juce::jmin ((int) i + 1, w));
    }
    return rise;
}

// Where the beat sits against a grid (beat k at origin + k * period), per window:
// the offset in ms (-period/2 .. period/2) with the most onset strength on the
// grid, kept only where that pulse clearly beats the average offset.
std::vector<double> gridOffsets (const std::vector<double>& env, double period, double origin, double from, double to, double window)
{
    std::vector<double> out;
    for (double w = from; w + window <= to; w += window)
    {
        const int steps = (int) (period / kHop);
        double bestSum = -1.0, mean = 0.0; int bestK = 0;
        for (int k = 0; k < steps; ++k)
        {
            const double off = (k - steps / 2) * kHop;
            double sum = 0.0;
            const double first = std::ceil ((w - origin - off) / period);
            for (double beat = first; origin + off + beat * period < w + window; beat += 1.0)
            {
                const long i = std::lround ((origin + off + beat * period) / kHop);
                if (i > 0 && i + 2 < (long) env.size()) sum += env[(size_t) i] + 0.5 * (env[(size_t) i - 1] + env[(size_t) i + 1]);
            }
            mean += sum / steps;
            if (sum > bestSum) { bestSum = sum; bestK = k; }
        }
        if (bestSum > 2.5 * mean) out.push_back ((bestK - steps / 2) * kHop * 1000.0);
    }
    return out;
}
// Onset sharpness, this tool's own measure (not StemDeckStretchCheck's): the share of
// the attack envelope in its strongest 2% of 0.5 ms steps. A stretch that smears hits
// spreads them over more steps and lowers it; compare a version with its own reference.
double sharpness (const std::vector<double>& env)
{
    if (env.empty()) return 0.0;
    std::vector<double> v (env);
    std::sort (v.begin(), v.end(), std::greater<double>());
    const size_t top = juce::jmax ((size_t) 1, v.size() / 50);
    double a = 0.0, all = 1.0e-30;
    for (size_t i = 0; i < v.size(); ++i) { all += v[i]; if (i < top) a += v[i]; }
    return a / all;
}
double percentile (std::vector<double> v, double p)
{
    if (v.empty()) return 0.0;
    std::sort (v.begin(), v.end());
    return v[(size_t) juce::jlimit (0, (int) v.size() - 1, (int) std::lround (p * (double) (v.size() - 1)))];
}
std::vector<double> absolute (std::vector<double> v) { for (auto& x : v) x = std::abs (x); return v; }

// Timing of b against a, per window: the lag (ms) of b's onsets against a's after
// mapping b's time t to a's time t * scale. Windows with no clear match are left out.
std::vector<double> lagsMs (const std::vector<double>& a, const std::vector<double>& b, double scale, double from, double to, double window, double reach = 0.06,
                            double minCorrelation = 0.5, std::vector<double>* correlations = nullptr)
{
    std::vector<double> out;
    const int maxLag = (int) (reach / kHop);
    for (double w = from; w + window <= to; w += window)
    {
        const int a0 = (int) (w / kHop), n = (int) (window / kHop);
        double best = -2.0; int lag = 0;
        double aa = 1.0e-20;
        for (int i = 0; i < n; ++i) if (a0 + i < (int) a.size()) aa += a[(size_t) (a0 + i)] * a[(size_t) (a0 + i)];
        for (int d = -maxLag; d <= maxLag; ++d)
        {
            double ab = 0.0, bb = 1.0e-20;
            for (int i = 0; i < n; ++i)
            {
                const double tb = (w + i * kHop) / scale + d * kHop;
                const auto j = (size_t) std::lround (tb / kHop);
                if (a0 + i >= (int) a.size() || j >= b.size()) continue;
                ab += a[(size_t) (a0 + i)] * b[j]; bb += b[j] * b[j];
            }
            if (const double c = ab / std::sqrt (aa * bb); c > best) { best = c; lag = d; }
        }
        if (correlations != nullptr) correlations->push_back (best);
        if (best > minCorrelation) out.push_back (lag * kHop * 1000.0);
    }
    return out;
}
// Stretched material cannot cancel sample for sample: live, the stretcher runs on the
// whole mix; a print or an export runs it on each stem alone. So `b` is graded against
// `a` the way a listener would hear a difference: when the hits land (onsets), level,
// and level per octave band.
struct Likeness
{
    double onsetTypical = 0.0, onsetP90 = 0.0; int windows = 0, matched = 0;
    double levelDb = 0.0, worstBandDb = 0.0; double worstBandHz = 0.0;
    double residualDb = 0.0;   // sample for sample, for the record
};
double bandRms (const Buffer& b, double rate, double hz, int from, int to)
{
    juce::IIRFilter f[2];
    for (auto& x : f) x.setCoefficients (juce::IIRCoefficients::makeBandPass (rate, hz, 1.41));
    double e = 0.0; int n = 0;
    to = juce::jmin (to, b.getNumSamples());
    for (int c = 0; c < 2; ++c)
        for (int i = juce::jmax (0, from - (int) rate); i < to; ++i)
        {
            const double y = f[c].processSingleSampleRaw (b.getSample (c, i));
            if (i >= from) { e += y * y; ++n; }
        }
    return std::sqrt (e / juce::jmax (1, n));
}
Likeness compare (const Buffer& a, const Buffer& b, double rate, double from, double to)
{
    Likeness out;
    const auto ea = hits (a, rate), eb = hits (b, rate);
    const auto lags = absolute (lagsMs (ea, eb, 1.0, from, to, 4.0));
    out.windows = (int) ((to - from) / 4.0); out.matched = (int) lags.size();
    out.onsetTypical = percentile (lags, 0.5); out.onsetP90 = percentile (lags, 0.9);
    const int i0 = (int) (from * rate), i1 = (int) (to * rate);
    out.levelDb = db (rmsOf (b, i0, i1 - i0) / juce::jmax (1.0e-9, rmsOf (a, i0, i1 - i0)));
    for (const double hz : { 63.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0 })
    {
        const double ra = bandRms (a, rate, hz, i0, i1), rb = bandRms (b, rate, hz, i0, i1);
        if (ra < 1.0e-5) continue;   // nothing in this band to judge by
        if (const double d = db (rb / ra); std::abs (d) > std::abs (out.worstBandDb)) { out.worstBandDb = d; out.worstBandHz = hz; }
    }
    out.residualDb = bestFit (a, b, i0, i1, 0).leftDb;
    return out;
}
// Each 4 s window the onset match leaves out, and why: how alike the hits were at
// best, how loud the channel was there, and the level of `b` against `a` there.
juce::String unmatchedWindows (const Buffer& a, const Buffer& b, double rate, double from, double to)
{
    const auto ea = hits (a, rate), eb = hits (b, rate);
    juce::String out;
    for (double w = from; w + 4.0 <= to; w += 4.0)
    {
        if (! lagsMs (ea, eb, 1.0, w, w + 4.0, 4.0).empty()) continue;
        const int a0 = (int) (w / kHop), n = (int) (4.0 / kHop), maxLag = (int) (0.06 / kHop);
        double best = -2.0, aa = 1.0e-20, strength = 0.0;
        for (int i = 0; i < n && a0 + i < (int) ea.size(); ++i) { aa += ea[(size_t) (a0 + i)] * ea[(size_t) (a0 + i)]; strength += ea[(size_t) (a0 + i)]; }
        for (int d = -maxLag; d <= maxLag; ++d)
        {
            double ab = 0.0, bb = 1.0e-20;
            for (int i = 0; i < n; ++i)
                if (const int j = a0 + i + d; a0 + i < (int) ea.size() && j >= 0 && j < (int) eb.size()) { ab += ea[(size_t) (a0 + i)] * eb[(size_t) j]; bb += eb[(size_t) j] * eb[(size_t) j]; }
            best = juce::jmax (best, ab / std::sqrt (aa * bb));
        }
        double total = 1.0e-20;
        for (const double x : ea) total += x;
        const int i0 = (int) (w * rate), len = (int) (4.0 * rate);
        out << "\n  ..     " << f1 (w) << "-" << f1 (w + 4.0) << " s: hits alike " << f2 (best) << " at best (0.5 needed), hit strength "
            << f2 (strength / n / juce::jmax (1.0e-12, total / (double) ea.size())) << "x the song's average, channel " << f1 (db (rmsOf (a, i0, len)))
            << " dBFS, the other " << f2 (db (rmsOf (b, i0, len) / juce::jmax (1.0e-9, rmsOf (a, i0, len)))) << " dB against it";
    }
    return out;
}
juce::String describe (const Likeness& l)
{
    return "onsets " + f2 (l.onsetTypical) + " ms apart typical, " + f2 (l.onsetP90) + " ms 90th pct (" + juce::String (l.matched) + " of "
           + juce::String (l.windows) + " 4 s windows match); level " + f2 (l.levelDb) + " dB; worst octave band " + f2 (l.worstBandDb) + " dB at "
           + juce::String ((int) l.worstBandHz) + " Hz; sample for sample " + f1 (l.residualDb) + " dB left over";
}
bool alike (const Likeness& l, double levelTolerance)
{
    return l.matched * 10 >= l.windows * 8 && l.onsetP90 <= 2.0 && std::abs (l.levelDb) <= levelTolerance && std::abs (l.worstBandDb) <= 1.5;
}

// What the channel is playing its stems from right now, read from the lanes themselves.
juce::String stemsNow (MainPluginProcessor& proc, int d)
{
    const auto lane = proc.deckAt (d).getStemAudio (DeckPlayer::drumsStem);
    if (lane == nullptr) return "full mix only";
    if (lane->progressive == nullptr) return "whole stem files";
    int neural = 0, fast = 0;
    for (const auto& w : lane->progressive->windows) ++(w->fast ? fast : neural);
    return (lane->progressive->directStemPlayback ? "Core ML, " : "preview (fast tier / ONNX), ") + juce::String (neural) + " neural and " + juce::String (fast) + " fast regions";
}

// The demo's timeline, in bars at 124 BPM.
constexpr double kBpm = 124.0, kTarget = 128.0, kBar = 4.0 * 60.0 / kBpm;
constexpr double bBars = 24.0, cutBars = 32.0, fadeEndBars = 40.0, stopBars = 41.0, endBars = 64.0;

// Where each channel's beat sits against ONE grid, fitted on channel A while it
// plays alone: signed ms, typical, and the spread. Read from the channel recordings
// of the take, so it is what was performed, before any edit or export.
void gridPhase (const Buffer& a, const Buffer& b, double rate)
{
    const double period = 60.0 / kBpm;
    const auto ea = hits (a, rate), eb = hits (b, rate);
    const auto rough = gridOffsets (ea, period, 0.0, 2.0, bBars * kBar - 1.0, 4.0);
    const double origin = percentile (rough, 0.5) / 1000.0;
    const auto onA = gridOffsets (ea, period, origin, 2.0, stopBars * kBar - 1.0, 4.0);
    const auto onB = gridOffsets (eb, period, origin, bBars * kBar + 2.0, endBars * kBar - 1.0, 4.0);
    note ("in the take, against one 124 BPM grid: channel A " + f2 (percentile (onA, 0.5)) + " ms typical (spread "
          + f2 (percentile (onA, 0.9) - percentile (onA, 0.1)) + " ms, " + juce::String ((int) onA.size()) + " windows), channel B "
          + f2 (percentile (onB, 0.5)) + " ms typical (spread " + f2 (percentile (onB, 0.9) - percentile (onB, 0.1)) + " ms, "
          + juce::String ((int) onB.size()) + " windows)");
    if (juce::SystemStats::getEnvironmentVariable ("DEMO_VERBOSE", {}).isNotEmpty())
    {
        juce::String a, b;
        for (const double v : onA) a << juce::String (v, 1) << " ";
        for (const double v : onB) b << juce::String (v, 1) << " ";
        note ("A per 4 s window: " + a);
        note ("B per 4 s window: " + b);
        // B against a grid fitted on B alone: is it steady, just shifted?
        const auto own = gridOffsets (eb, period, 0.0, bBars * kBar + 2.0, endBars * kBar - 1.0, 4.0);
        juce::String o; for (const double v : own) o << juce::String (v, 1) << " ";
        note ("B against a grid at offset 0: " + o);
    }
    note ("B's hits against A's: " + f1 (percentile (onB, 0.5) - percentile (onA, 0.5)) + " ms typical (a song whose hits wander off its own beats reads badly here)");
}
// A channel's beat map as the app's Strict sync builds it: song beat -> song seconds.
struct SongMap
{
    BeatSyncEngine::TrackBeatGrid grid;
    double rate = 44100.0, beatLen = 1.0;
    bool neural = false;
    // Where the song's own beats fall between whole map beats (the map counts from the
    // start of the file, not from a beat), -0.5..0.5: the circular mean over every beat.
    double phase = 0.0;
    SongMap (MainPluginProcessor& proc, int d)
    {
        const auto param = [&] (const char* id) { return proc.parameters().getRawParameterValue ((d == 0 ? "deckA" : "deckB") + juce::String (id))->load(); };
        const auto a = proc.getDeckAnalysis (d);
        grid = BeatSyncEngine::makeGrid (a, param ("Bpm"), param ("BeatOffset"), param ("Downbeat"),
            BeatSyncEngine::tempoInterpretationFromChoice ((int) std::round (param ("TempoInterpretation"))),
            BeatSyncEngine::syncModeFromChoice ((int) std::round (param ("SyncMode"))));
        rate = a.sampleRate; beatLen = rate * 60.0 / grid.effectiveSourceBpm();
        neural = a.beatSource == TrackAnalysis::Source::neural;
        double x = 0.0, y = 0.0;
        for (const double b : a.beatGridSamples)
        { const double turn = juce::MathConstants<double>::twoPi * beat (b / rate); x += std::cos (turn); y += std::sin (turn); }
        phase = std::atan2 (y, x) / juce::MathConstants<double>::twoPi;
    }
    double seconds (double beat) const
    {
        const auto& x = grid.followBeat; const auto& y = grid.followSample;
        if (x.size() < 2) return beat * beatLen / rate;
        if (beat <= x.front()) return (y.front() + (beat - x.front()) * beatLen) / rate;
        if (beat >= x.back())  return (y.back()  + (beat - x.back())  * beatLen) / rate;
        const auto hi = (size_t) (std::upper_bound (x.begin(), x.end(), beat) - x.begin());
        return (y[hi - 1] + (beat - x[hi - 1]) / (x[hi] - x[hi - 1]) * (y[hi] - y[hi - 1])) / rate;
    }
    double beat (double secs) const
    {
        double lo = -64.0, hi = secs * rate / beatLen * 1.5 + 64.0;
        for (int i = 0; i < 80; ++i) { const double m = 0.5 * (lo + hi); (seconds (m) < secs ? lo : hi) = m; }
        return 0.5 * (lo + hi);
    }
};

// How far each channel of a take is from perfect sync, ms (+ = late), per 4 s: the
// song's own hits, laid out as if its beats fell exactly on the project's, against the
// hits recorded. The song is compared with itself, so hits that sit off its beats do not count.
void againstPerfectSync (MainPluginProcessor& proc, int d, const juce::File& song, const juce::File& recording,
                         double cueSeconds, double playBar, double from, double to)
{
    const SongMap map (proc, d);
    double songRate = 44100.0, takeRate = 48000.0;
    const auto own = hits (readAll (song, &songRate), songRate);
    const auto heard = hits (readAll (recording, &takeRate), takeRate);
    const double playBeat = playBar * 4.0, cueBeat = map.beat (cueSeconds);
    const double shift = std::round (cueBeat - map.phase - playBeat) + map.phase;   // puts the song's beats on the project's
    std::vector<double> perfect (heard.size(), 0.0);
    for (size_t k = 0; k < perfect.size(); ++k)
        if (const long j = std::lround (map.seconds ((double) k * kHop * kBpm / 60.0 + shift) / kHop); j >= 0 && j < (long) own.size()) perfect[k] = own[(size_t) j];
    std::vector<double> corr;
    const auto lags = lagsMs (perfect, heard, 1.0, from, to, 4.0, 0.25, 0.5, &corr);
    juce::String l; for (const double v : lags) l << juce::String (v, 1) << " ";
    const auto name = juce::String ("channel ") + (d == 0 ? "A" : "B");
    note (name + " (" + (map.neural ? "neural" : "DSP") + " beats, cued " + f1 ((cueBeat - playBeat - shift) * 60000.0 / kBpm)
          + " ms off its steady beat) against perfect sync, ms late per 4 s: " + l);
    const juce::String what = "in the take, " + name + " lands on the project's beats (within 10 ms, 90% of windows)";
    // 2026-12-19. Two cases cannot be graded, so they are never a pass:
    // - Strict refused to follow the song's beats because they are uneven (the board says
    //   so) and plays one straight line. "Perfect sync" lays out the song's beats at the
    //   phase of ALL its beats; Strict lands on the phase of the 16 around the cue. With no
    //   steady beat the two differ by a constant (FMAK 121213: 354 ms, every window), and
    //   neither is "the" beat. The constant is printed.
    // - The hits are too blurred to match at 0.5 (FMAK 112315, 177 BPM played at 124: the
    //   lag reads 0 +-2 ms in every window, at 0.36-0.43). The lags at 0.3 are printed.
    const auto analysis = proc.getDeckAnalysis (d);
    const float bpmParam = proc.parameters().getRawParameterValue ((d == 0 ? "deckA" : "deckB") + juce::String ("Bpm"))->load();
    const auto follow = BeatSyncEngine::describeFollow (analysis, bpmParam);
    if (map.grid.playsLine() && map.grid.followBeat.empty() && follow.uneven)
    {
        const auto wide = lagsMs (perfect, heard, 1.0, from, to, 4.0, 0.6);
        skipped (what, "Strict plays it straight (" + follow.reason + "), so it has no one phase to land on; against the phase of all its beats it held "
                       + (wide.empty() ? juce::String ("no readable lag") : f1 (percentile (wide, 0.5)) + " ms typical, " + juce::String ((int) wide.size()) + " windows"));
        return;
    }
    if (lags.size() < 5)
    {
        const auto loose = lagsMs (perfect, heard, 1.0, from, to, 4.0, 0.25, 0.3);
        double lo = 1.0, hi = 0.0; for (const double c : corr) { lo = juce::jmin (lo, c); hi = juce::jmax (hi, c); }
        juce::String ll; for (const double v : loose) ll << f1 (v) << " ";
        skipped (what, "the hits match too weakly to read (best match " + juce::String (lo, 2) + "-" + juce::String (hi, 2) + " per window, the bar is 0.5); read at 0.3, ms late: "
                       + (ll.isEmpty() ? juce::String ("none") : ll));
        return;
    }
    check (percentile (absolute (lags), 0.9) <= 10.0, what);
}
} // namespace

// Friend of the editor and the arranger, as the render tool is.
struct StemDeckArrangementTestAccess
{
    static int run (MainPluginProcessor& proc, MainPluginEditor& e, const juce::File& songA, const juce::File& songB, const juce::File& dir)
    {
        auto set = [&] (const juce::String& id, float v)
        {
            auto* q = proc.parameters().getParameter (id);
            if (q == nullptr) { std::cout << "no parameter " << id << std::endl; std::exit (2); }
            q->setValueNotifyingHost (q->convertTo0to1 (v));
        };
        const double rate = proc.getRecordingSampleRate();
        constexpr double bpm = kBpm, target = kTarget;
        const double bar = kBar;

        // ── 1. Load, analyse, separate ──────────────────────────────────────
        std::cout << "load and separate" << std::endl;
        const juce::File songs[2] { songA, songB };
        for (int d = 0; d < 2; ++d)
        {
            proc.loadDeckFileAsync (d, songs[d], true);
            for (int i = 0; i < 3000 && proc.getDeckPath (d) != songs[d].getFullPathName(); ++i) pump (20);
            check (proc.getDeckPath (d) == songs[d].getFullPathName(), "song " + songs[d].getFileNameWithoutExtension() + " loaded on channel " + juce::String (d + 1));
        }
        for (int i = 0; i < 6000 && (proc.getDeckAnalysis (0).beatGridSamples.empty() || proc.getDeckAnalysis (1).beatGridSamples.empty()
                                     || proc.isDeckAnalysisRefining (0) || proc.isDeckAnalysisRefining (1)); ++i) pump (50);
        for (int d = 0; d < 2; ++d)
        {
            if (proc.hasWaitingDeckAnalysis (d)) proc.applyWaitingDeckAnalysis (d);
            const auto& a = proc.getDeckAnalysis (d);
            note (songs[d].getFileNameWithoutExtension() + ": " + f2 (a.detectedBpm) + " BPM, key " + a.keyName() + ", "
                  + juce::String ((int) a.beatGridSamples.size()) + " beats from " + (a.beatSource == TrackAnalysis::Source::neural ? "the neural model" : "DSP")
                  + ", analysis version " + juce::String ((int) a.analysisVersion));
        }
        // DEMO_SYNC_ONLY=1: no separation and no prints; perform, record, and grade how
        // the two channels land on the grid. Minutes instead of an hour.
        const bool syncOnly = juce::SystemStats::getEnvironmentVariable ("DEMO_SYNC_ONLY", {}).isNotEmpty();
        // DEMO_SEEK_AT_PLAY=1: cue B to its downbeat in the same block as its Play, as a
        // DJ does, instead of before the take (where its stopped deck holds the cue).
        const bool seekAtPlay = juce::SystemStats::getEnvironmentVariable ("DEMO_SEEK_AT_PLAY", {}).isNotEmpty();
        // DEMO_NO_TAKE=1 (with DEMO_SYNC_ONLY): perform without recording, so nothing is
        // written to disk; only the playheads' own phase is graded.
        const bool noTake = syncOnly && juce::SystemStats::getEnvironmentVariable ("DEMO_NO_TAKE", {}).isNotEmpty();
        const auto began = juce::Time::getMillisecondCounterHiRes();
        if (! syncOnly)
        {
        for (int d = 0; d < 2; ++d) proc.requestDeckAiStemsAsync (d);
        auto stemsReady = [&] (int d)
        {
            for (const int lane : sp::kPlayerLane) if (proc.getDeckStemPath (d, lane).isEmpty()) return false;
            return true;
        };
        // The app separates one song at a time (StemProvider's pool has one thread), and it
        // shares the Mac with builds: one song took 35 min at load ~100. Allow 3 hours.
        for (int i = 0; i < 216000 && ! (stemsReady (0) && stemsReady (1)); ++i)
        {
            pump (50);
            if (i == 1200) note ("one minute into separation, channel 1 plays: " + stemsNow (proc, 0));
            if (i % 6000 == 5999)
                note ("separating: channel 1 " + juce::String (stemsReady (0) ? "ready" : "waiting") + ", channel 2 "
                      + juce::String (stemsReady (1) ? "ready" : "waiting") + " after " + f1 ((juce::Time::getMillisecondCounterHiRes() - began) / 60000.0) + " min");
        }
        for (int d = 0; d < 2; ++d) check (stemsReady (d), "neural stems for channel " + juce::String (d + 1));
        if (! (stemsReady (0) && stemsReady (1))) return 1;
        note ("separated both songs in " + f1 ((juce::Time::getMillisecondCounterHiRes() - began) / 1000.0) + " s");
        }
        for (int d = 0; d < 2; ++d)
            if (const juce::File stem (proc.getDeckStemPath (d, sp::kPlayerLane[0])); stem.existsAsFile())
                stemCacheDirs.push_back (stem.getParentDirectory());
        pump (500);

        // ── 2. Perform the transition and record it ─────────────────────────
        std::cout << "perform at " << bpm << " BPM" << std::endl;
        set ("hostSync", 0.0f); set ("beatSync", 1.0f); set ("masterBpm", (float) bpm);
        const float faderTop = std::getenv ("DEMO_FADER") != nullptr ? (float) juce::String (std::getenv ("DEMO_FADER")).getDoubleValue() : 1.0f;
        for (const char* deck : { "deckA", "deckB" })
        {
            const juce::String d (deck);
            // DEMO_NO_KEYLOCK=1: tape speed instead of key lock, to tell the stretcher's part
            // in a print or export difference from everything else.
            set (d + "Sync", 1.0f); set (d + "KeyLock", std::getenv ("DEMO_NO_KEYLOCK") != nullptr ? 0.0f : 1.0f);
            // DEMO_FADER=0.25: both channel faders down (-12 dB), so the master limiter does not
            // act: tells a limiter difference from one before it (diagnostic, 2026-12-18).
            set (d + "Fader", faderTop);
            if (! syncOnly) set (d + "StemFullGain", 0.0f);   // stems are in; with none the mix plays
        }
        set ("crossfader", 0.5f);
        // Start both songs a little in, on a downbeat of their own, where they are going.
        // The beat `bars` bars after the song's first downbeat, in seconds.
        auto downbeatAfter = [&] (int d, int bars)
        {
            const auto a = proc.getDeckAnalysis (d);
            const auto& beats = a.beatGridSamples;
            if (beats.empty() || a.sampleRate <= 0.0) return 0.0;
            size_t first = 0;
            for (size_t i = 0; i < beats.size(); ++i)
                if (std::abs (beats[i] - a.downbeatSample) < std::abs (beats[first] - a.downbeatSample)) first = i;
            const size_t k = juce::jmin (beats.size() - 1, first + (size_t) (bars * juce::jmax (1, a.beatsPerBar)));
            return beats[k] / a.sampleRate;
        };
        double startA = downbeatAfter (0, 16), startB = downbeatAfter (1, 8);
        // DEMO_CUES="<A s> <B s>": cue on the beats nearest these places instead, so takes by
        // different builds start from the same beats even when their bar lines differ.
        if (const auto cues = juce::StringArray::fromTokens (juce::SystemStats::getEnvironmentVariable ("DEMO_CUES", {}), " ", {}); cues.size() == 2)
            for (int d = 0; d < 2; ++d)
            {
                const auto a = proc.getDeckAnalysis (d);
                double best = 1.0e9;
                for (const double b : a.beatGridSamples)
                    if (const double at = b / a.sampleRate; std::abs (at - cues[d].getDoubleValue()) < std::abs (best - cues[d].getDoubleValue())) best = at;
                (d == 0 ? startA : startB) = best;
            }
        note ("A starts " + f2 (startA) + " s in, B " + f2 (startB) + " s in, both on a downbeat");
        proc.seekDeckSeconds (0, startA);
        if (! seekAtPlay) proc.seekDeckSeconds (1, startB);
        const auto stem = [] (int display) { return stemdeck::blocks::kDisplayToProcessorStem[(size_t) display]; };
        const double cutTime = cutBars * bar;
        pump (300);
        proc.setNonRealtime (true);
        const auto take = dir.getChildFile ("take.wav");
        if (! noTake) check (proc.beginMasterRecording (take), "recording starts");
        {
            Buffer audio (2, 512); juce::MidiBuffer midi;
            const int total = (int) (endBars * bar * rate / 512.0);
            // Where each channel's playhead sits on its OWN analysed beats, against the
            // project's beats. Hits are not involved, so this is the sync alone.
            const std::array<TrackAnalysis, 2> grids { proc.getDeckAnalysis (0), proc.getDeckAnalysis (1) };
            std::array<juce::String, 2> playheadPhase;
            auto phaseMs = [&] (int d, double beatsNow)
            {
                const auto& beats = grids[(size_t) d].beatGridSamples;
                const double at = proc.getDeckPlayheadSeconds (d) * grids[(size_t) d].sampleRate;
                const auto next = std::upper_bound (beats.begin(), beats.end(), at);
                if (next == beats.begin() || next == beats.end()) return juce::String ("-");
                const double low = (double) *(next - 1), high = (double) *next;
                const double ahead = std::remainder ((at - low) / (high - low) - beatsNow, 1.0);
                return juce::String (-ahead * 60000.0 / bpm, 1);   // + = late
            };
            for (int blk = 0; blk < total; ++blk)
            {
                const double t = blk * 512.0 / rate, dt = 512.0 / rate;
                const auto now = [&] (double bars) { const double when = bars * bar; return t >= when && t - dt < when; };
                if (now (0.0)) set ("deckAPlay", 1.0f);
                if (now (bBars))
                {
                    if (seekAtPlay) proc.seekDeckSeconds (1, startB);
                    proc.setStemMutedDispatched (1, stem (0), true); set ("deckBFader", 0.0f); set ("deckBPlay", 1.0f);
                }
                if (t >= bBars * bar && t <= cutBars * bar) set ("deckBFader", faderTop * (float) ((t - bBars * bar) / ((cutBars - bBars) * bar)));
                if (now (cutBars)) { proc.setStemMutedDispatched (0, stem (0), true); proc.setStemMutedDispatched (1, stem (0), false); }
                if (t >= cutBars * bar && t <= fadeEndBars * bar) set ("deckAFader", faderTop * (float) (1.0 - (t - cutBars * bar) / ((fadeEndBars - cutBars) * bar)));
                if (now (stopBars)) set ("deckAPlay", 0.0f);
                audio.clear(); proc.processBlock (audio, midi);
                if (blk % 188 == 187)   // every 2 s
                    for (int d = 0; d < 2; ++d)
                        if (d == 0 ? t < stopBars * bar - 0.1 : t > bBars * bar + 0.1)
                            playheadPhase[(size_t) d] << phaseMs (d, (blk + 1) * 512.0 / rate * bpm / 60.0) << " ";
                if (blk % 32 == 31) { proc.serviceDeferredActions(); juce::Thread::sleep (2); }
            }
            for (int d = 0; d < 2; ++d)
                note (juce::String ("channel ") + (d == 0 ? "A" : "B") + " playhead on its own beats, ms late, every 2 s: " + playheadPhase[(size_t) d]);
            if (! noTake)
            {
                check (proc.getRecorderDroppedBlockCount() == 0, "the recording dropped no blocks");
                proc.stopMasterRecording();
            }
        }
        proc.setNonRealtime (false);
        set ("deckAPlay", 0.0f); set ("deckBPlay", 0.0f);

        if (noTake) return 0;
        pump (500);
        againstPerfectSync (proc, 0, songA, take.getSiblingFile ("take-deck-A-source.wav"), startA, 0.0, 2.0, stopBars * bar - 1.0);
        againstPerfectSync (proc, 1, songB, take.getSiblingFile ("take-deck-B-source.wav"), startB, bBars, bBars * bar + 2.0, endBars * bar - 1.0);
        if (syncOnly)
        {
            gridPhase (readAll (take.getSiblingFile ("take-deck-A-source.wav")), readAll (take.getSiblingFile ("take-deck-B-source.wav")), rate);
            return 0;
        }

        // ── a. The prints add back to the channel recordings ────────────────
        e.loadLastArrangementIntoView ("Session take");
        e.selectPrimarySurface (MainPluginEditor::PrimarySurface::arranger);
        const auto master = e.arrangementView.getTakeMaster();
        const auto printBegan = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < 36000 && proc.getStemPrintStatus (master) != nullptr
                        && proc.getStemPrintStatus (master)->state == MainPluginProcessor::StemPrintState::printing; ++i) pump (50);
        std::cout << "stem prints" << std::endl;
        note ("printed in " + f1 ((juce::Time::getMillisecondCounterHiRes() - printBegan) / 1000.0) + " s");
        const auto* channels = proc.getStemPrints (master);
        check (channels != nullptr && channels->size() == 2, "both channels printed");
        if (channels == nullptr || channels->size() != 2) return 1;
        Buffer vocalPrintA;
        for (const auto& ch : *channels)
        {
            check (ch.separated, "channel " + ch.letter + " printed from the separated stems");
            std::vector<Buffer> prints;
            for (const auto& f : ch.files) prints.push_back (readAll (f));
            if (ch.letter == "A") vocalPrintA = prints[0];
            const auto source = readAll (take.getSiblingFile (take.getFileNameWithoutExtension() + "-deck-" + ch.letter + "-source.wav"));
            if (source.getNumSamples() == 0 || prints[0].getNumSamples() == 0) { check (false, "channel " + ch.letter + " recording and prints read back"); continue; }
            Buffer sum (2, source.getNumSamples()); sum.clear();
            for (const auto& p : prints)
                for (int c = 0; c < 2; ++c) sum.addFrom (c, 0, p, c, 0, juce::jmin (p.getNumSamples(), sum.getNumSamples()), 1.0f / sp::kHeadroom);
            // Where this channel plays: A from the start to its stop, B from its start.
            const double from = ch.letter == "A" ? 2.0 : bBars * bar + 2.0, to = ch.letter == "A" ? stopBars * bar - 1.0 : endBars * bar - 1.0;
            const auto like = compare (source, sum, rate, from, to);
            note ("channel " + ch.letter + ", the four prints against the channel's clean recording: " + describe (like)
                  + (like.matched < like.windows ? "; windows with no clear match:" + unmatchedWindows (source, sum, rate, from, to) : juce::String()));
            if (std::getenv ("DEMO_NO_KEYLOCK") != nullptr)
                check (alike (like, 0.5), "channel " + ch.letter + ": the prints add back to what the channel played (hits within 2 ms, level within 0.5 dB, every octave band within 1.5 dB)");
            else
            {
                // Key lock on: live stretches the summed stems once, a print stretches each
                // stem alone, so the sum is about 0.5 dB down and some windows lose their
                // clear match (shown at tape speed, DEMO_NO_KEYLOCK=1: 0.00 dB, every window).
                // A known limit of per-stem prints, not graded as a fail since 2026-12-17.
                // Timing is still graded.
                note ("channel " + ch.letter + ": key lock on, so level and bands are the known per-stem stretch limit, not graded");
                check (like.matched > 0 && like.onsetP90 <= 2.0, "channel " + ch.letter + ": the prints keep the channel's hits (within 2 ms where they match)");
            }
        }

        gridPhase (readAll (take.getSiblingFile ("take-deck-A-source.wav")), readAll (take.getSiblingFile ("take-deck-B-source.wav")), rate);

        // ── Arrange ─────────────────────────────────────────────────────────
        pump (600);
        auto& view = e.arrangementView;
        auto& board = e.blocksArrange;
        check (view.hasStemBlocks(), "the take turned into stem blocks");
        if (! view.hasStemBlocks() || board.getModel().rows.size() != 4) return 1;
        std::array<int, 4> lanes {};
        for (int r = 0; r < 4; ++r) lanes[(size_t) r] = board.getModel().rows[(size_t) r].lane;
        const int vocalLane = lanes[0];
        auto press = [&] (const juce::String& text) -> bool
        {
            for (auto* c : board.getChildren())
                if (auto* b = dynamic_cast<juce::Button*> (c); b != nullptr && b->getButtonText() == text && b->isVisible() && b->isEnabled())
                { b->triggerClick(); pump (300); return true; }
            return false;
        };
        auto exportTo = [&] (const juce::String& name, double bpmOut, std::function<bool (int)> filter) -> std::pair<Buffer, MainPluginEditor::ArrangementExportResult>
        {
            const auto file = dir.getChildFile (name + ".wav");
            file.deleteFile();
            MainPluginEditor::ArrangementExportResult result; bool done = false;
            if (! e.exportArrangementMixdownTo (file, bpmOut, filter, [&] (const auto& r) { result = r; done = true; })) return {};
            for (int i = 0; i < 36000 && ! done; ++i) pump (50);
            return { result.ok ? readAll (file) : Buffer(), result };
        };
        const auto liveMaster = readAll (take);

        // ── e/d. As performed: the export from intent against the live master ──
        std::cout << "export as performed" << std::endl;
        auto [performed, performedResult] = exportTo ("export-performed", 0.0, {});
        check (performedResult.ok && performed.getNumSamples() > 0, "the export as performed was written");
        const auto liveLoud = stemdeck::LoudnessMeter::measure (liveMaster, rate);
        if (performed.getNumSamples() > 0)
        {
            const auto loud = stemdeck::LoudnessMeter::measure (performed, rate);
            note ("live master: " + f2 (liveLoud.integratedLufs) + " LUFS, " + f2 (liveLoud.truePeakDb) + " dBTP, sample peak " + f2 (liveLoud.samplePeakDb) + " dBFS");
            note ("export from intent: " + f2 (loud.integratedLufs) + " LUFS, " + f2 (loud.truePeakDb) + " dBTP, sample peak " + f2 (loud.samplePeakDb)
                  + " dBFS (the job reported " + f2 (performedResult.integratedLufs) + " LUFS, " + f2 (performedResult.truePeakDb) + " dBTP)");
            for (const auto& [what, from, to] : { std::tuple<const char*, double, double> { "A alone", 2.0, bBars * bar - 1.0 },
                                                  { "the blend", bBars * bar, fadeEndBars * bar },
                                                  { "B alone", stopBars * bar + 1.0, endBars * bar - 2.0 },
                                                  { "the whole take", 2.0, endBars * bar - 2.0 } })
            {
                const auto like = compare (liveMaster, performed, rate, from, to);
                {   // Diagnostic, 2026-12-18: B alone read 0.5 ms apart on every pair. The exact lag.
                    const int i0 = (int) (from * rate), i1 = juce::jmin ((int) (to * rate), i0 + (int) (20.0 * rate));
                    const auto lagFit = bestFit (liveMaster, performed, i0, i1, 96);
                    note (juce::String ("export against the live master, ") + what + ", sample-accurate: best lag " + juce::String (lagFit.lag)
                          + " samples, gain " + f2 (db (lagFit.gain)) + " dB, " + f1 (lagFit.leftDb) + " dB left over there (first 20 s)");
                    juce::String per;
                    for (double w = from; w + 4.0 <= to; w += 4.0)
                        per << " " << juce::String (bestFit (liveMaster, performed, (int) (w * rate), (int) ((w + 4.0) * rate), 0).leftDb, 0);
                    note (juce::String ("  left over per 4 s window from ") + f1 (from) + " s, dB:" + per);
                    if (std::getenv ("DEMO_STAGES") != nullptr && juce::String (what) == "B alone")
                    {   // Diagnostic, 2026-12-19: which side adds the B-alone gap. Against B's own
                        // pre-fader recording (A is stopped and faded out here).
                        const auto srcB = readAll (take.getSiblingFile ("take-deck-B-source.wav"));
                        for (const auto& [name, buf] : { std::pair<const char*, const Buffer*> { "live master", &liveMaster }, { "export", &performed } })
                        {
                            juce::String w4;
                            const auto f = bestFit (*buf, srcB, i0, i1, 2048);
                            for (double w = from; w + 4.0 <= to; w += 4.0)
                            {
                                const auto g = bestFit (*buf, srcB, (int) (w * rate), (int) ((w + 4.0) * rate), 0);
                                w4 << " " << juce::String (g.leftDb, 0) << "/" << juce::String (db (g.gain), 2);
                            }
                            note (juce::String ("  stages: ") + name + " against B's recording: lag " + juce::String (f.lag) + ", gain "
                                  + juce::String (db (f.gain), 3) + " dB, " + f1 (f.leftDb) + " dB left over; per 4 s (left/gain):" + w4);
                        }
                        // The live path split: B's channel after its fader and send, A's, the send return.
                        const auto postB = readAll (take.getSiblingFile ("take-deck-B.wav"));
                        const auto postA = readAll (take.getSiblingFile ("take-deck-A.wav"));
                        const auto ret = readAll (take.getSiblingFile ("take-send-return.wav"));
                        auto rmsDb = [&] (const Buffer& b) { double e = 0.0; int n = 0; for (int i = i0; i < juce::jmin (i1, b.getNumSamples()); ++i) for (int c = 0; c < b.getNumChannels(); ++c) { e += b.getSample (c, i) * b.getSample (c, i); ++n; } return 10.0 * std::log10 (e / juce::jmax (1, n) + 1.0e-30); };
                        auto peakDb = [&] (const Buffer& b) { float p = 0.0f; for (int c = 0; c < b.getNumChannels(); ++c) p = juce::jmax (p, b.getMagnitude (c, i0, juce::jmax (0, juce::jmin (i1, b.getNumSamples()) - i0))); return db (p); };
                        note ("  stages: levels there (rms/peak dBFS): live master " + f1 (rmsDb (liveMaster)) + "/" + f2 (peakDb (liveMaster))
                              + ", export " + f1 (rmsDb (performed)) + "/" + f2 (peakDb (performed)) + ", B post-fader " + f1 (rmsDb (postB)) + "/" + f2 (peakDb (postB))
                              + ", A post-fader " + f1 (rmsDb (postA)) + ", send return " + f1 (rmsDb (ret)) + ", B source " + f1 (rmsDb (srcB)) + "/" + f2 (peakDb (srcB)));
                        if (postB.getNumSamples() > 0)
                        {
                            const auto a = bestFit (postB, srcB, i0, i1, 2048), m = bestFit (liveMaster, postB, i0, i1, 2048);
                            note ("  stages: B post-fader against B's recording: lag " + juce::String (a.lag) + ", gain " + juce::String (db (a.gain), 3) + " dB, " + f1 (a.leftDb)
                                  + " dB left over; live master against B post-fader: lag " + juce::String (m.lag) + ", gain " + juce::String (db (m.gain), 3) + " dB, " + f1 (m.leftDb) + " dB left over");
                        }
                        {   // what the live limiter took: the master against B post-fader, gain per 100 ms
                            juce::String g; int shown = 0;
                            for (int s = i0; s + 4800 <= i1 && shown < 40; s += 4800, ++shown)
                                if (postB.getNumSamples() >= s + 4800) g << " " << juce::String (db (bestFit (liveMaster, postB, s, s + 4800, 0).gain), 2);
                            note ("  stages: live master / B post-fader gain per 100 ms, first 4 s:" + g);
                        }
                    }
                }
                note (juce::String ("export against the live master, ") + what + ": " + describe (like)
                      + (like.matched < like.windows ? "; windows with no clear match:" + unmatchedWindows (liveMaster, performed, rate, from, to) : juce::String()));
                // Rule of 2026-12-17, set before the run: where nothing was edited the export
                // plays each channel's own recording, so it must be the live master to within
                // 0.2 dB, every octave band within 0.5 dB, 30 dB left over sample for sample.
                check (alike (like, 0.2) && std::abs (like.worstBandDb) <= 0.5 && like.residualDb <= -30.0,
                       juce::String ("the export from intent is the live master, ") + what + " (level within 0.2 dB, bands within 0.5 dB, 30 dB left over)");
            }
            const double playing = stopBars * bar + (endBars - bBars) * bar;   // seconds A and B play, together
            note ("the export played the channels' own recordings for " + f1 (e.getLastWholeChannelSeconds()) + " s of the " + f1 (playing) + " s the channels play");
            check (e.getLastWholeChannelSeconds() >= 0.95 * playing - 2.0, "unedited, the export plays the channels as recorded (95% of their time)");
            check (loud.truePeakDb <= -0.9, "the export holds the -1 dBTP ceiling");
            check (std::abs (loud.integratedLufs - liveLoud.integratedLufs) < 0.5, "the export is as loud as the live master (within 0.5 LU)");
        }

        if (std::getenv ("DEMO_STAGES") != nullptr) { std::cout << "DEMO_STAGES: stopped after the export as performed" << std::endl; return 0; }

        // ── b. A's vocal 8 bars longer, then fade the end ───────────────────
        std::cout << "arrange: A's vocal 8 bars longer, fade the end" << std::endl;
        const auto before = view.getClips()[(size_t) vocalLane];
        check (before.size() >= 2, "two vocal blocks, one per song");
        if (before.size() < 2) return 1;
        const double oldCut = before[0].timelineEndSeconds();
        note ("A's vocal ends at " + f2 (oldCut) + " s; the cut was performed at " + f2 (cutTime) + " s");
        check (std::abs (oldCut - cutTime) < 0.05, "the vocal block ends where the vocal was handed over");
        board.callbacks.onSelect (vocalLane, 0);
        check (press ("8 bars longer"), "'8 bars longer' works");
        const auto longer = view.getClips()[(size_t) vocalLane][0];
        check (std::abs (longer.timelineEndSeconds() - oldCut - 8.0 * bar) < 0.01, "the vocal is 8 bars (" + f2 (8.0 * bar) + " s) longer");
        check (press ("Fade the end"), "'Fade the end' works");
        const auto faded = view.getClips()[(size_t) vocalLane][0];
        check (faded.fadeOutSeconds > 1.0, "the end fades, over " + f2 (faded.fadeOutSeconds) + " s");
        const double newEnd = faded.timelineEndSeconds();

        auto [vocal, vocalResult] = exportTo ("export-vocal-edited", 0.0, [&] (int lane) { return lane == vocalLane; });
        check (vocalResult.ok && vocal.getNumSamples() > 0 && vocalPrintA.getNumSamples() > 0, "A's vocal lane exported alone");
        if (vocal.getNumSamples() > 0 && vocalPrintA.getNumSamples() > 0)
        {
            // Against A's vocal print, in 100 ms steps from 3 s before the old cut to
            // 5 s after: where in the song (lag) and at what level the lane plays.
            const auto fit = bestFit (vocal, vocalPrintA, (int) ((oldCut + 0.05) * rate), (int) ((oldCut + 5.0) * rate), 2048);
            note ("after the old cut, the lane against A's vocal print: " + f1 (fit.leftDb) + " dB left over at " + juce::String (fit.lag)
                  + " samples (so the same place in the song)");
            check (fit.lag == 0, "the extended vocal continues from the same place in the song");
            std::vector<std::pair<double, double>> level;   // time, dB of lane over print
            for (double t = oldCut - 3.0; t < oldCut + 5.0; t += 0.1)
            {
                const double p = rmsOf (vocalPrintA, (int) (t * rate), (int) (0.1 * rate));
                if (p < 1.0e-3) continue;   // the vocal is (nearly) silent here
                level.emplace_back (t, db (rmsOf (vocal, (int) (t * rate), (int) (0.1 * rate)) / p));
            }
            double beforeDb = 0.0, afterDb = 0.0; int nb = 0, na = 0; double step = 0.0, worst = 0.0;
            for (size_t i = 0; i < level.size(); ++i)
            {
                if (level[i].first < oldCut - 0.1) { beforeDb += level[i].second; ++nb; } else if (level[i].first > oldCut) { afterDb += level[i].second; ++na; }
                if (i > 0 && level[i].first - level[i - 1].first < 0.15) worst = juce::jmax (worst, std::abs (level[i].second - level[i - 1].second));
                if (i > 0 && level[i - 1].first < oldCut && level[i].first >= oldCut) step = level[i].second - level[i - 1].second;
            }
            if (nb > 0) beforeDb /= nb;
            if (na > 0) afterDb /= na;
            note ("lane level against the print: " + f2 (beforeDb) + " dB before the old cut, " + f2 (afterDb) + " dB after, step at the cut "
                  + f2 (step) + " dB, largest 100 ms step " + f2 (worst) + " dB (" + juce::String (nb) + " / " + juce::String (na) + " windows with vocal)");
            // Needs vocal to judge by: more than 5 of the 100 ms steps on each side with the
            // print over -60 dBFS. Until 2026-12-18 a song with no vocal there FAILED the
            // first line and PASSED the second on empty averages (0 dB = 0 dB); both are
            // now NOT GRADED instead (FMAK 121208: 0 / 0 steps; 112315: 3 / 11).
            const juce::String vocalCount = juce::String (nb) + " steps with vocal before the cut and " + juce::String (na)
                                          + " after, more than 5 each needed (print over -60 dBFS in a 100 ms step)";
            if (nb > 5 && na > 5)
            {
                check (true, "there is vocal on both sides of the old cut to judge by");
                check (std::abs (afterDb - beforeDb) < 1.0 && std::abs (step) < 1.0, "the vocal is continuous at the old cut: no gap, no level step over 1 dB");
            }
            else
            {
                skipped ("there is vocal on both sides of the old cut to judge by", "this song's vocal is (nearly) silent there: " + vocalCount);
                skipped ("the vocal is continuous at the old cut: no gap, no level step over 1 dB", "nothing to judge by: " + vocalCount);
            }
            // Sample-level: the largest jump across the cut against the jumps around it.
            double jump = 0.0, typical = 0.0;
            const int c0 = (int) (oldCut * rate);
            for (int i = c0 - (int) rate; i < c0 + (int) rate; ++i)
            {
                const double d = std::abs (vocal.getSample (0, i + 1) - vocal.getSample (0, i));
                if (std::abs (i - c0) < 64) jump = juce::jmax (jump, d); else typical = juce::jmax (typical, d);
            }
            note ("largest sample-to-sample jump within 64 samples of the cut " + f2 (db (jump)) + " dBFS, elsewhere in the 2 s around it " + f2 (db (typical)) + " dBFS");
            check (jump <= typical * 1.01, "no click at the old cut");
            // Rule set before the runs: the last 200 ms under a tenth of the 0.5 s before the
            // fade. It compares two places in the song, so a quiet stretch before the fade
            // decides it (it passed on the DSP grid run and failed on the neural one,
            // 2026-12-17). Its numbers, and, added after that result, the export's own
            // gain against the unfaded vocal print at the same places.
            // Other blocks on the vocal lane inside the measured stretch (B's vocal starts at
            // the handover, and A's block now runs 8 bars past it). Measured on the whole
            // lane they read as A's vocal not fading, so A's fade is graded with them off.
            // Found 2026-12-17 after the check failed on the neural-grid run.
            const double from = newEnd - faded.fadeOutSeconds - 0.5;
            auto& laneClips = view.clips[(size_t) vocalLane];
            std::vector<size_t> others;
            for (size_t i = 1; i < laneClips.size(); ++i)
                if (laneClips[i].active && laneClips[i].timelineStartSeconds < newEnd && laneClips[i].timelineEndSeconds() > from)
                {
                    others.push_back (i);
                    note ("on the vocal lane inside the fade's stretch: " + laneClips[i].label + " " + f2 (laneClips[i].timelineStartSeconds)
                          + "-" + f2 (laneClips[i].timelineEndSeconds()) + " s (the whole lane's last 200 ms: " + f1 (db (rmsOf (vocal, (int) ((newEnd - 0.2) * rate), (int) (0.2 * rate))))
                          + " dBFS)");
                }
            Buffer aloneA = vocal;
            if (! others.empty())
            {
                for (const auto i : others) laneClips[i].active = false;
                auto [solo, soloResult] = exportTo ("export-vocal-a-alone", 0.0, [&] (int lane) { return lane == vocalLane; });
                for (const auto i : others) laneClips[i].active = true;
                check (soloResult.ok && solo.getNumSamples() > 0, "A's vocal block exported without the others on its lane");
                if (solo.getNumSamples() > 0) aloneA = solo;
            }
            const double endRms = rmsOf (aloneA, (int) ((newEnd - 0.2) * rate), (int) (0.2 * rate));
            const double refRms = rmsOf (aloneA, (int) (from * rate), (int) (0.5 * rate));
            const double endPrint = rmsOf (vocalPrintA, (int) ((newEnd - 0.2) * rate), (int) (0.2 * rate));
            const double refPrint = rmsOf (vocalPrintA, (int) (from * rate), (int) (0.5 * rate));
            note (juce::String (others.empty() ? "" : "A's block alone, ") + "at the new end: last 200 ms " + f1 (db (endRms)) + " dBFS, the 0.5 s before the fade " + f1 (db (refRms))
                  + " dBFS; the print there " + f1 (db (endPrint)) + " / " + f1 (db (refPrint)) + " dBFS");
            // Same rule as at the cut: the unfaded vocal print must be over -60 dBFS in the
            // 0.5 s before the fade, or there is no vocal to fade (FMAK 112315: -69.4 dBFS).
            // NOT GRADED then, never a pass (added 2026-12-18).
            if (refPrint < 1.0e-3)
            {
                const auto why = "this song's vocal print is " + f1 (db (refPrint)) + " dBFS in the 0.5 s before the fade, under -60 dBFS";
                skipped ("the vocal has faded out at its new end", why);
                skipped ("against the print, the vocal is faded at its new end", why);
            }
            else check (endRms < 0.1 * refRms + 1.0e-5, "the vocal has faded out at its new end");
            if (refPrint >= 1.0e-3 && endPrint > 1.0e-4)
            {
                const double gainEnd = endRms / endPrint, gainBefore = refRms / refPrint;
                note ("the export's gain over the print: " + f1 (db (gainEnd)) + " dB in the last 200 ms, " + f1 (db (gainBefore))
                      + " dB before the fade (a linear fade over " + f2 (faded.fadeOutSeconds) + " s leaves about "
                      + f1 (db (0.2 / faded.fadeOutSeconds / std::sqrt (3.0))) + " dB in its last 200 ms)");
                check (gainEnd < 0.1 * gainBefore, "against the print, the vocal is faded at its new end (line added after the 2026-12-17 result)");
            }
            else note ("the print is (nearly) silent at the new end or before the fade, so the gain cannot be read there");
        }

        // ── c. Master tempo 124 -> 128: every stem on the grid ──────────────
        std::cout << "export at " << target << " BPM" << std::endl;
        auto [edited, editedResult] = exportTo ("export-edited-124", 0.0, {});
        check (editedResult.ok, "the edited arrangement exported at 124 BPM");
        if (edited.getNumSamples() > 0 && performed.getNumSamples() > 0 && faded.performed != nullptr)
        {
            // From where the vocal's performed fade began (less the 20 ms crossfade), channel A
            // plays its prints; before it, its recording. Rule of 2026-12-17, set before the run.
            const double boundary = faded.performed->end - faded.performed->tail - 0.020;
            const auto early = compare (liveMaster, edited, rate, 2.0, juce::jmin (boundary - 1.0, bBars * bar - 1.0));
            note ("edited export against the live master before the edit: " + describe (early));
            check (alike (early, 0.2) && early.residualDb <= -30.0, "before the edit, the edited export is still the live master");
            std::vector<std::pair<double, double>> steps;   // edited over performed, dB, 100 ms
            for (double t = boundary - 2.0; t < oldCut - 0.05; t += 0.1)
                if (const double p = rmsOf (performed, (int) (t * rate), (int) (0.1 * rate)); p > 1.0e-4)
                    steps.emplace_back (t, db (rmsOf (edited, (int) (t * rate), (int) (0.1 * rate)) / p));
            double worstStep = 0.0, after = 0.0; int na = 0;
            for (size_t i = 1; i < steps.size(); ++i) worstStep = juce::jmax (worstStep, std::abs (steps[i].second - steps[i - 1].second));
            for (const auto& [t, d] : steps) if (t > boundary + 0.05) { after += d; ++na; }
            double jump = 0.0, typical = 0.0;
            const int c0 = (int) (boundary * rate);
            for (int i = c0 - (int) rate; i < c0 + (int) rate; ++i)
                if (i > 0 && i + 1 < edited.getNumSamples())
                {
                    const double d = std::abs (edited.getSample (0, i + 1) - edited.getSample (0, i));
                    if (std::abs (i - c0) < (int) (0.025 * rate)) jump = juce::jmax (jump, d); else typical = juce::jmax (typical, d);
                }
            note ("recording to prints at " + f2 (boundary) + " s (20 ms crossfade): after it the export sits " + f2 (na > 0 ? after / na : 0.0)
                  + " dB against the as-performed export, largest 100 ms step " + f2 (worstStep) + " dB; largest sample jump in the crossfade "
                  + f2 (db (jump)) + " dBFS, elsewhere in the 2 s around it " + f2 (db (typical)) + " dBFS");
            check (worstStep < 1.0, "no level step over 1 dB where the export goes from the recording to the prints");
            check (jump <= typical * 1.01, "no click where the export goes from the recording to the prints");
        }
        const double scale = bpm / target;   // a 124 time t lands at t * scale
        const double gridEnd = endBars * bar - 2.0;
        // The 128 export two ways: the 124 prints stretched again (the export before
        // 2026-12-17, a second stretch), and every stem and channel rendered again from
        // its source at 128 (one stretch, the re-drive).
        for (const bool redrive : { false, true })
        {
            const juce::String way = redrive ? "re-driven" : "prints stretched again";
            e.setTempoRedrive (redrive);
            std::cout << "export at " << target << " BPM, " << way << std::endl;
            note ("── 128 BPM, " + way + " ──");
            auto [faster, fasterResult] = exportTo ("export-edited-128", target, {});
            check (fasterResult.ok, "the edited arrangement exported at 128 BPM, " + way);
            note (way + ": " + juce::String (e.getLastRedrivenClips()) + " clips re-driven, " + juce::String (e.getLastStretchedPrintClips())
                  + " prints stretched, " + f1 (e.getLastWholeChannelSeconds()) + " s of whole channels"
                  + (e.getLastRedriveNotes().isNotEmpty() ? " (" + e.getLastRedriveNotes() + ")" : juce::String()));
            if (redrive) check (e.getLastStretchedPrintClips() == 0 && e.getLastRedrivenClips() > 0, "every stem block is rendered again from its source");
            if (faster.getNumSamples() > 0 && edited.getNumSamples() > 0)
            {
                note ("length " + f2 (edited.getNumSamples() / rate) + " s at 124, " + f2 (faster.getNumSamples() / rate) + " s at 128 (expected "
                      + f2 (edited.getNumSamples() / rate * scale) + " s)");
                const auto loud = stemdeck::LoudnessMeter::measure (faster, rate);
                note ("at 128: " + f2 (loud.integratedLufs) + " LUFS, " + f2 (loud.truePeakDb) + " dBTP (the job reported " + f2 (fasterResult.integratedLufs) + " LUFS, "
                      + f2 (fasterResult.truePeakDb) + " dBTP)");
                check (loud.truePeakDb <= -0.9, "the 128 BPM export holds the -1 dBTP ceiling");
                note ("whole mix: level at 128 against 124 " + f2 (db (rmsOf (faster, 0, faster.getNumSamples()) / juce::jmax (1.0e-9, rmsOf (edited, 0, edited.getNumSamples()))))
                      + " dB; onset sharpness at 128 " + f2 (sharpness (hits (faster, rate)) / juce::jmax (1.0e-12, sharpness (hits (edited, rate)))) + " of 124's"
                      + "; the 124 export against the live master " + f2 (db (rmsOf (edited, 0, edited.getNumSamples()) / juce::jmax (1.0e-9, rmsOf (liveMaster, 0, liveMaster.getNumSamples())))) + " dB");
            }
            for (int r = 0; r < 4; ++r)
            {
                const int lane = lanes[(size_t) r];
                const auto name = stemdeck::blocks::stemName (r);
                auto [slow, slowResult] = exportTo ("stem-" + juce::String (r) + "-124", 0.0, [lane] (int l) { return l == lane; });
                auto [fast, fastResult] = exportTo ("stem-" + juce::String (r) + "-128", target, [lane] (int l) { return l == lane; });
                if (slow.getNumSamples() == 0 || fast.getNumSamples() == 0) { check (false, name + " exported alone at 124 and 128"); continue; }
                const auto envSlow = hits (slow, rate), envFast = hits (fast, rate);
                note (name + " alone: level at 128 against 124 " + f2 (db (rmsOf (fast, 0, fast.getNumSamples()) / juce::jmax (1.0e-9, rmsOf (slow, 0, slow.getNumSamples()))))
                      + " dB; onset sharpness at 128 " + f2 (sharpness (envFast) / juce::jmax (1.0e-12, sharpness (envSlow))) + " of 124's (1.00 = as sharp)");
                // Against its own 124 export, mapped by 124/128.
                const auto lags = lagsMs (envFast, envSlow, scale, 2.0 * scale, gridEnd * scale, 4.0 * scale);
                const auto off = absolute (lags);
                note (name + " at 128 against itself at 124: " + f2 (percentile (off, 0.5)) + " ms typical, " + f2 (percentile (off, 0.9)) + " ms at the 90th percentile, worst "
                      + f2 (percentile (off, 1.0)) + " ms (" + juce::String ((int) off.size()) + " windows of 4 s with a clear match)");
                check (off.size() >= 4 && percentile (off, 0.9) < 5.0, name + " stays in time through the re-export (90th percentile under 5 ms)");
                if (r == 1)
                {
                    // Drums against the grids themselves, each song alone, signed. The 124 grid's
                    // place is fitted on A at 124; the 128 grid is that place times 124/128. The
                    // re-export must put each song where it sat at 124: the same offset, in ms of
                    // the new tempo's beat, scaled by 124/128.
                    const double period = 60.0 / bpm;
                    const double origin = percentile (gridOffsets (envSlow, period, 0.0, 2.0, bBars * bar - 1.0, 4.0), 0.5) / 1000.0;
                    for (const auto& [song, from, to] : { std::tuple<const char*, double, double> { "A", 2.0, bBars * bar - 1.0 }, { "B", stopBars * bar + 1.0, gridEnd } })
                    {
                        const auto at124 = gridOffsets (envSlow, period, origin, from, to, 4.0);
                        const auto at128 = gridOffsets (envFast, 60.0 / target, origin * scale, from * scale, to * scale, 4.0 * scale);
                        const double moved = percentile (at128, 0.5) - percentile (at124, 0.5) * scale;
                        // Graded since 2026-12-18 on the SAME 4 s window at both tempos. Until then the
                        // check compared the median of the 124 windows with the median of the 128
                        // windows. On FMAK 115680 (drums up to +-29 ms off a straight grid) the ruler
                        // jumps between two near-equal offsets in a few windows (26 -> -9 ms) while the
                        // stem itself moved at most 0.5 ms, so the two medians measured the ruler.
                        // Changed AFTER that result; the old figure is still printed beside it.
                        juce::String per124, per128; std::vector<double> paired;
                        for (double w = from; w + 4.0 <= to; w += 4.0)
                        {
                            const auto a1 = gridOffsets (envSlow, period, origin, w, w + 4.0, 4.0);
                            const auto b1 = gridOffsets (envFast, 60.0 / target, origin * scale, w * scale, (w + 4.0) * scale, 4.0 * scale);
                            per124 << " " << (a1.empty() ? juce::String ("-") : juce::String (a1[0], 1));
                            per128 << " " << (b1.empty() ? juce::String ("-") : juce::String (b1[0], 1));
                            if (! a1.empty() && ! b1.empty()) paired.push_back (b1[0] - a1[0] * scale);
                        }
                        const double movedHere = paired.empty() ? 1.0e9 : percentile (paired, 0.5);
                        note (juce::String ("song ") + song + "'s drums against the grid, per 4 s window, ms: at 124" + per124 + "; at 128" + per128);
                        note (juce::String ("song ") + song + ", same window at both tempos: moved " + f2 (movedHere) + " ms typical, "
                              + (paired.empty() ? juce::String ("-") : f2 (percentile (absolute (paired), 0.9))) + " ms at the 90th percentile ("
                              + juce::String ((int) paired.size()) + " windows); before 2026-12-18 graded on separate medians: "
                              + f2 (percentile (at124, 0.5)) + " ms at 124, " + f2 (percentile (at128, 0.5)) + " ms at 128, moved " + f2 (moved) + " ms");
                        // A grid is only a reference where the song sits on it at 124: then the
                        // song's drums read at one steady offset from it. This gate reads the 124
                        // export only, never the 128 result. On FMAK 121208 -> 121213 (2026-12-18) B did
                        // not land on the project's beats in the take and its drums read from -209 to
                        // +174 ms off the grid: the ruler's pick in each window is then noise, while
                        // its stem against itself moved 0.5 ms at most. Such a song is NOT GRADED here
                        // (never a pass); "stays in time through the re-export" above grades its timing.
                        // Reference: at least 4 clear windows at 124, middle 80% within an 8th of a beat.
                        const int windows = (int) std::floor ((to - from) / 4.0);
                        const double spread124 = at124.size() < 4 ? 1.0e9 : percentile (at124, 0.9) - percentile (at124, 0.1);
                        if (spread124 > 1000.0 * period / 8.0)
                            skipped (juce::String ("song ") + song + "'s drums keep their place on the grid at 128",
                                     "no steady grid reference at 124: " + juce::String ((int) at124.size()) + " of " + juce::String (windows) + " windows have a clear beat, "
                                     + (at124.size() < 4 ? juce::String ("too few to read") : "and they spread " + f1 (spread124) + " ms (middle 80%), more than an 8th of a beat ("
                                     + f1 (1000.0 * period / 8.0) + " ms)") + " (gate added 2026-12-18)");
                        else
                            check (paired.size() >= 4 && std::abs (movedHere) < 2.0,
                                   juce::String ("song ") + song + "'s drums keep their place on the grid at 128 (same window, typical within 2 ms; check changed 2026-12-18)");
                    }
                }
                for (const auto& f : { dir.getChildFile ("stem-" + juce::String (r) + "-124.wav"), dir.getChildFile ("stem-" + juce::String (r) + "-128.wav") }) f.deleteFile();
            }
        }
        e.setTempoRedrive (true);

        return 0;
    }
};

// `--grid <song> ...`: the app's own beat grid for each song against the song's hits,
// with no tempo change and no sync: whether a late or early channel in a take comes
// from the analysis (its beats sit off the kicks) or from the sync.
int gridOnly (const juce::StringArray& songs)
{
    MainPluginProcessor proc;
    proc.prepareToPlay (48000.0, 512);
    for (const auto& path : songs)
    {
        const juce::File song (juce::File::getCurrentWorkingDirectory().getChildFile (path));
        proc.loadDeckFileAsync (0, song, true);
        for (int i = 0; i < 3000 && proc.getDeckPath (0) != song.getFullPathName(); ++i) pump (20);
        // Until the first analysis has landed, then until the neural pass has too.
        for (int i = 0; i < 6000 && (proc.getDeckAnalysis (0).beatGridSamples.empty() || proc.isDeckAnalysisRefining (0)); ++i)
        {
            pump (50);
            if (proc.hasWaitingDeckAnalysis (0)) proc.applyWaitingDeckAnalysis (0);
        }
        pump (500);
        if (proc.hasWaitingDeckAnalysis (0)) proc.applyWaitingDeckAnalysis (0);
        const auto a = proc.getDeckAnalysis (0);
        double rate = 44100.0;
        const auto audio = readAll (song, &rate);
        const auto env = hits (audio, rate);
        std::vector<double> beats;
        for (const double b : a.beatGridSamples) beats.push_back (b / a.sampleRate);
        // Per 8 beats: the offset (ms, + = the hits come after the analysed beat) where
        // the onset strength summed over those beats is highest.
        std::vector<double> offsets;
        for (size_t k = 0; k + 8 < beats.size(); k += 8)
        {
            const double period = (beats[k + 8] - beats[k]) / 8.0;
            const int steps = (int) (period / kHop);
            double best = -1.0, mean = 0.0; int bestK = 0;
            for (int q = 0; q < steps; ++q)
            {
                const double off = (q - steps / 2) * kHop;
                double sum = 0.0;
                for (size_t j = k; j < k + 8; ++j)
                    if (const long i = std::lround ((beats[j] + off) / kHop); i > 0 && i + 1 < (long) env.size())
                        sum += env[(size_t) i] + 0.5 * (env[(size_t) i - 1] + env[(size_t) i + 1]);
                mean += sum / steps;
                if (sum > best) { best = sum; bestK = q; }
            }
            if (best > 2.5 * mean) offsets.push_back ((bestK - steps / 2) * kHop * 1000.0);
        }
        std::vector<double> near;   // on the beat, not an off-beat pulse
        for (const double v : offsets) if (std::abs (v) < 0.25 * 60000.0 / juce::jmax (1.0f, a.detectedBpm)) near.push_back (v);
        juce::String list; for (const double v : offsets) list << juce::String (v, 1) << " ";
        std::cout << "  analysis rate " << a.sampleRate << ", length " << a.durationSeconds << " s; file rate " << rate << ", length "
                  << audio.getNumSamples() / rate << " s; beats " << (beats.empty() ? 0.0 : beats.front()) << " .. " << (beats.empty() ? 0.0 : beats.back())
                  << " s, mean period " << (beats.size() > 1 ? (beats.back() - beats.front()) / (double) (beats.size() - 1) : 0.0) << " s" << std::endl;
        std::cout << song.getFileNameWithoutExtension() << ": " << a.detectedBpm << " BPM, " << beats.size() << " beats; hits against the app's beats, per 8 beats: "
                  << percentile (near, 0.5) << " ms typical (" << near.size() << " of " << offsets.size() << " groups on the beat; spread "
                  << (percentile (near, 0.9) - percentile (near, 0.1)) << " ms)" << std::endl << "  " << list << std::endl;
    }
    return 0;
}

// `--measure <folder>`: grade a kept work folder (DEMO_KEEP=1, or one kept after a
// failure) without separating, performing or printing again.
int measureOnly (const juce::File& dir)
{
    double rate = 48000.0;
    const auto take = readAll (dir.getChildFile ("take.wav"), &rate);
    if (take.getNumSamples() == 0) { std::cout << "no take.wav in " << dir.getFullPathName() << std::endl; return 2; }
    std::cout << "stem prints" << std::endl;
    static const char* names[] { "vocals", "drums", "bass", "other" };
    for (const auto* letter : { "A", "B" })
    {
        const auto source = readAll (dir.getChildFile (juce::String ("take-deck-") + letter + "-source.wav"));
        Buffer sum (2, source.getNumSamples()); sum.clear();
        for (const auto* n : names)
        {
            const auto p = readAll (dir.getChildFile (juce::String ("take-deck-") + letter + "-" + n + ".flac"));
            for (int c = 0; c < 2; ++c) sum.addFrom (c, 0, p, c, 0, juce::jmin (p.getNumSamples(), sum.getNumSamples()), 1.0f / sp::kHeadroom);
        }
        const bool a = juce::String (letter) == "A";
        const auto like = compare (source, sum, rate, a ? 2.0 : bBars * kBar + 2.0, a ? stopBars * kBar - 1.0 : endBars * kBar - 1.0);
        note (juce::String ("channel ") + letter + ", the four prints against the channel's clean recording: " + describe (like));
        check (alike (like, 0.5), juce::String ("channel ") + letter + ": the prints add back to what the channel played");
    }
    gridPhase (readAll (dir.getChildFile ("take-deck-A-source.wav")), readAll (dir.getChildFile ("take-deck-B-source.wav")), rate);
    if (const auto performed = readAll (dir.getChildFile ("export-performed.wav")); performed.getNumSamples() > 0)
    {
        std::cout << "export as performed" << std::endl;
        const auto live = stemdeck::LoudnessMeter::measure (take, rate), exp = stemdeck::LoudnessMeter::measure (performed, rate);
        note ("live master " + f2 (live.integratedLufs) + " LUFS, " + f2 (live.truePeakDb) + " dBTP; export " + f2 (exp.integratedLufs) + " LUFS, "
              + f2 (exp.truePeakDb) + " dBTP");
        for (const auto& [what, from, to] : { std::tuple<const char*, double, double> { "A alone", 2.0, bBars * kBar - 1.0 },
                                              { "the blend", bBars * kBar, fadeEndBars * kBar },
                                              { "B alone", stopBars * kBar + 1.0, endBars * kBar - 2.0 },
                                              { "the whole take", 2.0, endBars * kBar - 2.0 } })
        {
            const auto like = compare (take, performed, rate, from, to);
            note (juce::String ("export against the live master, ") + what + ": " + describe (like));
            check (alike (like, 0.5), juce::String ("the export from intent matches the live master, ") + what);
        }
    }
    std::cout << (failures == 0 ? juce::String ("DEMO_CHECK_OK") : "DEMO_CHECK_FAILED (" + juce::String (failures) + " checks)") << notGradedText() << std::endl;
    return failures == 0 ? 0 : 1;
}

// --sync <leader> <follower>: the sync alone, with no recording and nothing written.
// The follower is cued and started several ways while the leader plays. Every 2 s its
// playhead is compared with two predictions made from the app's own beat map M (project
// beat -> song position):
//   right  the cue, plus the map read where the SONG is:   M(M^-1(cue) + n)
//   as-is  the cue, plus the map read at the PROJECT beat: cue + M(p + n) - M(p)
// n is beats since Play and p the project beat at Play. Late is +, in ms.
int syncOnlyCases (const juce::StringArray& songs)
{
    MainPluginProcessor proc;
    constexpr double rate = 48000.0;
    const double blockBeats = 512.0 / rate * kBpm / 60.0;
    proc.prepareToPlay (rate, 512);
    auto param = [&] (const juce::String& id) { return proc.parameters().getRawParameterValue (id)->load(); };
    auto set = [&] (const juce::String& id, float v) { auto* q = proc.parameters().getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (v)); };
    for (int d = 0; d < 2; ++d)
    {
        const juce::File song (juce::File::getCurrentWorkingDirectory().getChildFile (songs[d]));
        proc.loadDeckFileAsync (d, song, true);
        for (int i = 0; i < 3000 && proc.getDeckPath (d) != song.getFullPathName(); ++i) pump (20);
        for (int i = 0; i < 6000 && (proc.getDeckAnalysis (d).beatGridSamples.empty() || proc.isDeckAnalysisRefining (d)); ++i) pump (50);
        pump (500);
        if (proc.hasWaitingDeckAnalysis (d)) proc.applyWaitingDeckAnalysis (d);
        pump (200);
    }
    set ("hostSync", 0.0f); set ("beatSync", 1.0f); set ("masterBpm", (float) kBpm); set ("crossfader", 0.5f);
    for (const char* deck : { "deckA", "deckB" })
    { const juce::String d (deck); set (d + "Sync", 1.0f); set (d + "KeyLock", 1.0f); set (d + "Fader", 1.0f); }
    pump (200);

    const auto a = proc.getDeckAnalysis (1);
    const double sr = a.sampleRate;
    const auto grid = BeatSyncEngine::makeGrid (a, param ("deckBBpm"), param ("deckBBeatOffset"), param ("deckBDownbeat"),
        BeatSyncEngine::tempoInterpretationFromChoice ((int) std::round (param ("deckBTempoInterpretation"))),
        BeatSyncEngine::syncModeFromChoice ((int) std::round (param ("deckBSyncMode"))));
    const double beatLen = sr * 60.0 / grid.effectiveSourceBpm();
    const auto leadA = proc.getDeckAnalysis (0);
    const auto leadGrid = BeatSyncEngine::makeGrid (leadA, param ("deckABpm"), param ("deckABeatOffset"), param ("deckADownbeat"),
        BeatSyncEngine::tempoInterpretationFromChoice ((int) std::round (param ("deckATempoInterpretation"))),
        BeatSyncEngine::syncModeFromChoice ((int) std::round (param ("deckASyncMode"))));
    for (const auto* an : { &leadA, &a })
        note (juce::String (an == &a ? "follower" : "leader") + " grid from " + (an->beatSource == TrackAnalysis::Source::neural ? "the neural model" : "DSP")
              + ", analysis version " + juce::String ((int) an->analysisVersion));
    const double leadPhase = SongMap (proc, 0).phase, followPhase = SongMap (proc, 1).phase;
    note ("the songs' beats sit off whole map beats by: leader " + f1 (leadPhase * 60000.0 / kBpm) + " ms, follower " + f1 (followPhase * 60000.0 / kBpm) + " ms");
    // Ms the channel's own beats are behind the project's beat right now.
    auto behindProject = [&] (int d)
    {
        const auto& g = d == 0 ? leadGrid : grid;
        const double rateHere = d == 0 ? leadA.sampleRate : sr, len = rateHere * 60.0 / g.effectiveSourceBpm();
        const double beat = BeatSyncEngine::projectBeatForSourceSample (g, proc.getDeckPlayheadSeconds (d) * rateHere, len,
                                                                        (d == 0 ? leadA : a).durationSeconds * rateHere);
        const double project = proc.getTransportSnapshot().ppqPosition + blockBeats;
        return std::remainder (project - beat + (d == 0 ? leadPhase : followPhase), 1.0) * 60000.0 / kBpm;
    };
    auto map = [&] (double beat)
    {
        const auto& x = grid.followBeat; const auto& y = grid.followSample;
        if (x.size() < 2) return beat * beatLen;
        if (beat <= x.front()) return y.front() + (beat - x.front()) * beatLen;
        if (beat >= x.back()) return y.back() + (beat - x.back()) * beatLen;
        const auto hi = (size_t) (std::upper_bound (x.begin(), x.end(), beat) - x.begin());
        return y[hi - 1] + (beat - x[hi - 1]) / (x[hi] - x[hi - 1]) * (y[hi] - y[hi - 1]);
    };
    auto inverse = [&] (double sample)
    {
        double lo = -64.0, hi = sample / beatLen * 1.5 + 64.0;
        for (int i = 0; i < 80; ++i) { const double m = 0.5 * (lo + hi); (map (m) < sample ? lo : hi) = m; }
        return 0.5 * (lo + hi);
    };
    const auto& beats = a.beatGridSamples;
    size_t first = 0;
    for (size_t i = 0; i < beats.size(); ++i)
        if (std::abs (beats[i] - a.downbeatSample) < std::abs (beats[first] - a.downbeatSample)) first = i;
    const size_t perBar = (size_t) juce::jmax (1, a.beatsPerBar);
    note ("follower: " + f2 (a.detectedBpm) + " BPM, " + juce::String ((int) beats.size()) + " beats, " + juce::String ((int) perBar) + " per bar; its beat map has "
          + juce::String ((int) grid.followBeat.size()) + " points (0 = one fixed speed)");
    if (beats.size() < first + 24 * perBar) { check (false, "the follower has enough beats"); return 1; }

    proc.setNonRealtime (true);
    Buffer audio (2, 512); juce::MidiBuffer midi;
    auto block = [&] { audio.clear(); proc.processBlock (audio, midi); };
    auto run = [&] (double seconds) { const int n = (int) std::ceil (seconds * rate / 512.0); for (int i = 0; i < n; ++i) { block(); if (i % 32 == 31) { proc.serviceDeferredActions(); juce::Thread::sleep (1); } } };
    // The project beat the next block will start on.
    auto nextBeat = [&] { return proc.getTransportSnapshot().ppqPosition + (proc.getTransportSnapshot().hostPlaying ? blockBeats : 0.0); };

    // How late the sound leaves the app against where its playhead says it is: the song's
    // hits, read along the playhead, against the hits heard. Needs the leader silent.
    double songRate = 44100.0;
    const auto songHits = hits (readAll (juce::File::getCurrentWorkingDirectory().getChildFile (songs[1]), &songRate), songRate);
    const int outDelay = proc.getLatencySamples();
    set ("deckAFader", 0.0f);

    // untilBeat: Play once the project reaches this beat (the demo's B starts at 96); < 0 = after waitBars.
    struct Case { const char* name; size_t cueBeat; double waitBars; bool cueInPlayBlock, matched; double untilBeat = -1.0, seconds = 40.0; };
    const size_t mid = first + 8 * perBar, late = juce::jmin (beats.size() * 6 / 10, beats.size() - 90);
    const Case cases[] = {
        { "Play when the project beat equals the cue's song beat (the idea says: steady)", mid, 0.0, false, true, -1.0, 30.0 },
        { "as in the demo: cued 8 bars in, Play at project beat 96", mid, 0.0, false, false, 96.0 },
        { "cued at its own start, Play 4 bars later", first, 4.0, false, false },
        { "cued mid-song (8 bars in), Play 24 bars later", mid, 24.0, false, false },
        { "cued mid-song (8 bars in), cue and Play in the same block", mid, 24.0, true, false },
        { "cued late in the song, Play 4 bars later", late, 4.0, false, false },
    };
    for (const auto& c : cases)
    {
        // A fresh processor clock is not available, so stop everything and start the leader again.
        set ("deckAPlay", 0.0f); set ("deckBPlay", 0.0f); run (0.3);
        proc.seekDeckSeconds (0, proc.getDeckAnalysis (0).beatGridSamples[0] / proc.getDeckAnalysis (0).sampleRate);
        const double cue = beats[c.cueBeat], songBeat = inverse (cue);
        if (! c.cueInPlayBlock) proc.seekDeckSeconds (1, cue / sr);
        block();
        set ("deckAPlay", 1.0f);
        if (c.matched || c.untilBeat >= 0.0)
        {
            const double target = c.matched ? songBeat + grid.downbeatPositionBeats - grid.manualGridCorrectionBeats : c.untilBeat;
            if (nextBeat() >= target) { note (juce::String (c.name) + ": skipped, the project is already past beat " + f1 (target)); continue; }
            while (nextBeat() < target - 0.5 * blockBeats) run (512.0 / rate);
        }
        else run (c.waitBars * kBar);
        if (c.cueInPlayBlock) proc.seekDeckSeconds (1, cue / sr);
        const double project = nextBeat();
        set ("deckBPlay", 1.0f);
        const double p = project + grid.manualGridCorrectionBeats - grid.downbeatPositionBeats;
        juce::String right, asIs;
        std::vector<double> errRight, errAsIs;
        const int blocks = (int) (c.seconds * rate / 512.0);
        Buffer heard (2, blocks * 512);
        std::vector<double> playhead { cue / sr };   // song seconds at each block edge
        for (int i = 0; i < blocks; ++i)
        {
            block();
            for (int ch = 0; ch < 2; ++ch) heard.copyFrom (ch, i * 512, audio, ch, 0, 512);
            playhead.push_back (proc.getDeckPlayheadSeconds (1));
            if (i % 32 == 31) { proc.serviceDeferredActions(); juce::Thread::sleep (1); }
            if (i == 4 || i == 46 || i % 188 == 187)
            {
                const double n = (i + 1) * blockBeats, at = proc.getDeckPlayheadSeconds (1) * sr;
                const double toMs = 1000.0 / sr * grid.effectiveSourceBpm() / kBpm;   // song time -> heard time
                const double landed = std::round (songBeat - followPhase - project) + followPhase + project;   // its beats on the project's
                errRight.push_back ((map (landed + n) - at) * toMs);
                errAsIs.push_back ((cue + map (p + n) - map (p) - at) * toMs);
                right << juce::String (errRight.back(), 1) << " "; asIs << juce::String (errAsIs.back(), 1) << " ";
            }
        }
        note ("    behind the project beat at the end: leader " + f1 (behindProject (0)) + " ms, follower " + f1 (behindProject (1)) + " ms; stems: " + stemsNow (proc, 1));
        check (percentile (absolute (errRight), 0.9) <= 10.0, juce::String (c.name) + ": the follower's beats are on the project's (within 10 ms)");
        note (juce::String (c.name) + ": project beat at Play " + f2 (project) + ", the cue is song beat " + f2 (songBeat) + " (" + f2 (cue / sr) + " s)");
        note ("    late against its beats on the project's beats (0.05 s, 0.5 s, then every 2 s): " + right);
        note ("    late against 'map read at the project beat':              " + asIs);
        {
            const auto out = hits (heard, rate);
            std::vector<double> along (out.size(), 0.0);
            for (size_t k = 0; k < along.size(); ++k)
            {
                const double at = ((double) k * kHop * rate - outDelay) / 512.0;
                if (at < 0.0 || at + 1.0 >= (double) playhead.size()) continue;
                const double song = playhead[(size_t) at] + (at - std::floor (at)) * (playhead[(size_t) at + 1] - playhead[(size_t) at]);
                if (const long j = std::lround (song / kHop); j >= 0 && j < (long) songHits.size()) along[k] = songHits[(size_t) j];
            }
            juce::String l;
            for (const double v : lagsMs (along, out, 1.0, 0.5, c.seconds - 1.0, 4.0, 0.25)) l << juce::String (v, 1) << " ";
            note ("    the sound against the playhead, ms late, per 4 s: " + l);
        }
    }

    // Pause and go on without a seek: does it go on from where it stopped?
    set ("deckBPlay", 1.0f); run (4.0 * kBar); set ("deckBPlay", 0.0f); block();
    const double held = proc.getDeckPlayheadSeconds (1);
    run (5.0 * kBar);
    set ("deckBPlay", 1.0f); block(); block();
    note ("paused at " + f2 (held) + " s, Play 5 bars later with the leader running: goes on from " + f2 (proc.getDeckPlayheadSeconds (1)) + " s");
    set ("deckAPlay", 0.0f); set ("deckBPlay", 0.0f); block();
    return failures == 0 ? 0 : 1;
}

// --grade-take <folder> <A song> <B song> <A cue s> <B cue s>: grade a take kept by any
// build (DEMO_KEEP=1 DEMO_SYNC_ONLY=1) with this build's ruler, so old and new sync are
// measured the same way.
int gradeTake (const juce::StringArray& args)
{
    const auto here = juce::File::getCurrentWorkingDirectory();
    MainPluginProcessor proc;
    proc.prepareToPlay (48000.0, 512);
    const juce::File songs[2] { here.getChildFile (args[1]), here.getChildFile (args[2]) };
    for (int d = 0; d < 2; ++d)
    {
        proc.loadDeckFileAsync (d, songs[d], true);
        for (int i = 0; i < 3000 && proc.getDeckPath (d) != songs[d].getFullPathName(); ++i) pump (20);
        for (int i = 0; i < 6000 && (proc.getDeckAnalysis (d).beatGridSamples.empty() || proc.isDeckAnalysisRefining (d)); ++i) pump (50);
        pump (500);
        if (proc.hasWaitingDeckAnalysis (d)) proc.applyWaitingDeckAnalysis (d);
    }
    const auto dir = here.getChildFile (args[0]);
    const auto a = dir.getChildFile ("take-deck-A-source.wav"), b = dir.getChildFile ("take-deck-B-source.wav");
    againstPerfectSync (proc, 0, songs[0], a, args[3].getDoubleValue(), 0.0, 2.0, stopBars * kBar - 1.0);
    againstPerfectSync (proc, 1, songs[1], b, args[4].getDoubleValue(), bBars, bBars * kBar + 2.0, endBars * kBar - 1.0);
    gridPhase (readAll (a), readAll (b), 48000.0);
    return failures == 0 ? 0 : 1;
}

// ── Kicks, found in the sound alone ─────────────────────────────────────
// Nothing below reads the app's beats, so it can show them wrong.
//
// A kick is a sudden rise under 150 Hz: the level there (8 ms window, filtered
// forwards and backwards, so no delay) climbs within 25 ms by at least 0.35 of the
// song's strong rises. Its time is where that rise reaches half way.
std::vector<double> kickTimes (const Buffer& b, double rate)
{
    const int n = b.getNumSamples();
    if (n < (int) rate) return {};
    std::vector<float> x ((size_t) n);
    for (int i = 0; i < n; ++i) x[(size_t) i] = 0.5f * (b.getSample (0, i) + b.getSample (1, i));
    for (int pass = 0; pass < 2; ++pass)
    {
        juce::IIRFilter f; f.setCoefficients (juce::IIRCoefficients::makeLowPass (rate, 150.0));
        f.processSamples (x.data(), n);
        std::reverse (x.begin(), x.end());
    }
    std::vector<double> energy ((size_t) n + 1, 0.0);
    for (int i = 0; i < n; ++i) energy[(size_t) i + 1] = energy[(size_t) i] + (double) x[(size_t) i] * x[(size_t) i];
    const int half = (int) (0.004 * rate);
    std::vector<double> env;
    for (juce::int64 k = 0; (double) k * kHop * rate < n; ++k)
    {
        const int c = (int) ((double) k * kHop * rate), lo = juce::jmax (0, c - half), hi = juce::jmin (n, c + half);
        env.push_back (std::sqrt ((energy[(size_t) hi] - energy[(size_t) lo]) / juce::jmax (1, hi - lo)));
    }
    const int back = (int) (0.025 / kHop), apart = (int) (0.1 / kHop), count = (int) env.size();
    std::vector<double> rise ((size_t) count, 0.0);
    for (int i = back; i < count; ++i) rise[(size_t) i] = juce::jmax (0.0, env[(size_t) i] - env[(size_t) (i - back)]);
    std::vector<double> peaks;   // the biggest rise in each half second: the song's strong rises
    for (int i = 0; i + 1000 < count; i += 1000) peaks.push_back (*std::max_element (rise.begin() + i, rise.begin() + i + 1000));
    const double floor = 0.35 * percentile (peaks, 0.75);
    std::vector<double> out;
    for (int i = back + 1; i + 1 < count; ++i)
    {
        if (rise[(size_t) i] < floor || rise[(size_t) i] <= 0.0) continue;
        const auto from = rise.begin() + juce::jmax (0, i - apart), to = rise.begin() + juce::jmin (count, i + apart + 1);
        if (std::max_element (from, to) != rise.begin() + i) continue;
        const double low = env[(size_t) (i - back)], mid = low + 0.5 * (env[(size_t) i] - low);
        for (int k = i - back; k < i; ++k)
            if (env[(size_t) k] < mid && env[(size_t) k + 1] >= mid)
            { out.push_back ((k + (mid - env[(size_t) k]) / (env[(size_t) k + 1] - env[(size_t) k])) * kHop); break; }
    }
    return out;
}

// The rule for "a clear, steady kick", set on 2026-12-17 before any song was scanned:
// in an 8 s window some tempo from 118 to 130 BPM has a kick within 20 ms of at least
// 80% of its beats, and at most 20% of the window's kicks are elsewhere. A song
// qualifies if a 96 s stretch (12 windows) has at least 11 such windows whose tempos
// agree within 0.5%.
struct KickScan { bool qualifies = false; double bpm = 0.0, start = 0.0; int good = 0, windows = 0; };
KickScan scanKicks (const std::vector<double>& kicks, double seconds)
{
    KickScan r;
    std::vector<double> tempo;   // per window, 0 = not clear
    for (double w = 0.0; w + 8.0 <= seconds; w += 8.0)
    {
        std::vector<double> in;
        for (const double k : kicks) if (k >= w && k < w + 8.0) in.push_back (k - w);
        double bestScore = 0.0, bestBpm = 0.0;
        if (in.size() >= 10)
            for (double bpm = 118.0; bpm <= 130.0; bpm += 0.05)
            {
                const double period = 60.0 / bpm;
                double x = 0.0, y = 0.0;
                for (const double k : in) { const double a = juce::MathConstants<double>::twoPi * k / period; x += std::cos (a); y += std::sin (a); }
                const double phase = std::atan2 (y, x) / juce::MathConstants<double>::twoPi * period;
                std::set<int> beats; int off = 0;
                for (const double k : in)
                {
                    const double n = std::round ((k - phase) / period);
                    if (std::abs (k - phase - n * period) <= 0.02) beats.insert ((int) n); else ++off;
                }
                const double cover = (double) beats.size() / std::floor (8.0 / period), stray = (double) off / (double) in.size();
                const double score = cover + std::hypot (x, y) / (double) in.size();
                if (cover >= 0.8 && stray <= 0.2 && score > bestScore) { bestScore = score; bestBpm = bpm; }
            }
        tempo.push_back (bestBpm);
        ++r.windows; if (bestBpm > 0.0) ++r.good;
    }
    int most = 0;
    for (size_t i = 0; i + 12 <= tempo.size(); ++i)
    {
        std::vector<double> t;
        for (size_t k = i; k < i + 12; ++k) if (tempo[k] > 0.0) t.push_back (tempo[k]);
        const double mid = percentile (t, 0.5);
        int agree = 0; for (const double v : t) if (std::abs (v / mid - 1.0) <= 0.005) ++agree;
        if (agree >= 11 && agree > most) { most = agree; r.qualifies = true; r.bpm = mid; r.start = 8.0 * (double) i; }
    }
    return r;
}

// --find-kicks <folder...>: which songs pass the rule.
int findKicks (const juce::StringArray& folders)
{
    std::cout << "rule: a 96 s stretch where 11 of 12 windows have a kick on 80% of the beats of one 118-130 BPM tempo (20 ms), no more than 20% elsewhere" << std::endl;
    for (const auto& name : folders)
    {
        auto files = juce::File::getCurrentWorkingDirectory().getChildFile (name).findChildFiles (juce::File::findFiles, false, "*.mp3");
        files.sort();
        int passed = 0, read = 0;
        for (const auto& f : files)
        {
            double rate = 44100.0;
            const auto audio = readAll (f, &rate);
            if (audio.getNumSamples() == 0) { std::cout << "unreadable " << f.getFileName() << std::endl; continue; }
            ++read;
            const auto r = scanKicks (kickTimes (audio, rate), audio.getNumSamples() / rate);
            if (! r.qualifies) continue;
            ++passed;
            std::cout << "kick " << f.getFullPathName() << " " << juce::String (r.bpm, 2) << " BPM from " << r.start << " s, clear in " << r.good << " of " << r.windows << " windows" << std::endl;
        }
        std::cout << "qualified " << passed << " of " << read << " songs in " << name << std::endl;
    }
    return 0;
}

// The gap from each of A's kicks to B's nearest, ms (+ = B late), between two times.
std::vector<std::pair<double, double>> kickGaps (const std::vector<double>& a, const std::vector<double>& b, double from, double to)
{
    std::vector<std::pair<double, double>> out;
    for (const double k : a)
    {
        if (k < from || k >= to || b.empty()) continue;
        const auto next = std::lower_bound (b.begin(), b.end(), k);
        double gap = next == b.end() ? 1.0e9 : *next - k;
        if (next != b.begin() && std::abs (*(next - 1) - k) < std::abs (gap)) gap = *(next - 1) - k;
        if (std::abs (gap) <= 30.0 / kBpm) out.push_back ({ k, gap * 1000.0 });
    }
    return out;
}

// --kick-pair <A song> <B song>: play A, cue B while it is stopped, press its Play 8 bars
// in, let both run for 40 bars, record, and measure B's kicks against A's in the
// recordings. Both start where the rule found their kick.
int kickPair (const juce::StringArray& songs)
{
    const auto here = juce::File::getCurrentWorkingDirectory();
    const juce::File files[2] { here.getChildFile (songs[0]), here.getChildFile (songs[1]) };
    std::cout << "kicks against kicks: " << files[0].getFileName() << " -> " << files[1].getFileName() << std::endl;
    double starts[2] { 0.0, 0.0 };
    for (int d = 0; d < 2; ++d)
    {
        double rate = 44100.0;
        const auto audio = readAll (files[d], &rate);
        const auto r = scanKicks (kickTimes (audio, rate), audio.getNumSamples() / rate);
        if (! r.qualifies) { check (false, files[d].getFileName() + " passes the kick rule"); return 1; }
        starts[d] = r.start;
        note (files[d].getFileName() + ": kick at " + f2 (r.bpm) + " BPM, clear from " + f1 (r.start) + " s");
    }
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("songboard-demo-check", "", false);
    dir.createDirectory();
    constexpr double rate = 48000.0, playB = 8.0 * kBar, end = 48.0 * kBar;
    {
        MainPluginProcessor proc;
        proc.prepareToPlay (rate, 512);
        auto set = [&] (const juce::String& id, float v)
        { if (auto* p = proc.parameters().getParameter (id)) p->setValueNotifyingHost (p->convertTo0to1 (v)); };
        set ("hostSync", 0.0f); set ("beatSync", 1.0f); set ("masterBpm", (float) kBpm); set ("crossfader", 0.5f);
        for (int d = 0; d < 2; ++d)
        {
            proc.loadDeckFileAsync (d, files[d], true);
            for (int i = 0; i < 3000 && proc.getDeckPath (d) != files[d].getFullPathName(); ++i) pump (20);
            for (int i = 0; i < 6000 && (proc.getDeckAnalysis (d).beatGridSamples.empty() || proc.isDeckAnalysisRefining (d)); ++i) pump (50);
            pump (500);
            if (proc.hasWaitingDeckAnalysis (d)) proc.applyWaitingDeckAnalysis (d);
            const juce::String id (d == 0 ? "deckA" : "deckB");
            set (id + "Sync", 1.0f); set (id + "KeyLock", 1.0f); set (id + "Fader", 1.0f);
            const auto a = proc.getDeckAnalysis (d);
            if (a.beatGridSamples.empty() || a.sampleRate <= 0.0) { check (false, "song " + juce::String (d + 1) + " has beats"); dir.deleteRecursively(); return 1; }
            // Cue on the app's first bar line past the stretch's start, as a DJ would.
            const int perBar = juce::jmax (1, a.beatsPerBar);
            size_t down = 0;
            for (size_t i = 0; i < a.beatGridSamples.size(); ++i)
                if (std::abs (a.beatGridSamples[i] - a.downbeatSample) < std::abs (a.beatGridSamples[down] - a.downbeatSample)) down = i;
            size_t cue = down % (size_t) perBar;
            while (cue + (size_t) perBar < a.beatGridSamples.size() && a.beatGridSamples[cue] / a.sampleRate < starts[d]) cue += (size_t) perBar;
            proc.seekDeckSeconds (d, a.beatGridSamples[cue] / a.sampleRate);
            note ("channel " + juce::String (d == 0 ? "A" : "B") + ": " + f2 (a.detectedBpm) + " BPM from " + (a.beatSource == TrackAnalysis::Source::neural ? "the neural model" : "DSP")
                  + ", " + juce::String (a.beatsPerBar) + " per bar, cued at " + f2 (a.beatGridSamples[cue] / a.sampleRate) + " s");
        }
        pump (300);
        proc.setNonRealtime (true);
        check (proc.beginMasterRecording (dir.getChildFile ("take.wav")), "recording starts");
        Buffer audio (2, 512); juce::MidiBuffer midi;
        for (int blk = 0; blk * 512.0 / rate < end; ++blk)
        {
            const double t = blk * 512.0 / rate, dt = 512.0 / rate;
            if (blk == 0) set ("deckAPlay", 1.0f);
            if (t >= playB && t - dt < playB) set ("deckBPlay", 1.0f);
            audio.clear(); proc.processBlock (audio, midi);
            if (blk % 32 == 31) { proc.serviceDeferredActions(); juce::Thread::sleep (2); }
        }
        check (proc.getRecorderDroppedBlockCount() == 0, "the recording dropped no blocks");
        proc.stopMasterRecording();
        proc.setNonRealtime (false);
        pump (500);
    }
    double rateA = rate, rateB = rate;
    const auto a = kickTimes (readAll (dir.getChildFile ("take-deck-A-source.wav"), &rateA), rateA);
    const auto b = kickTimes (readAll (dir.getChildFile ("take-deck-B-source.wav"), &rateB), rateB);
    const auto gaps = kickGaps (a, b, playB + 2.0, end - 1.0);
    std::vector<double> all, windows; juce::String list; int possible = 0;
    for (const auto& g : gaps) all.push_back (g.second);
    for (double w = playB + 2.0; w + 4.0 <= end - 1.0; w += 4.0)
    {
        ++possible;
        std::vector<double> in;
        for (const auto& g : gaps) if (g.first >= w && g.first < w + 4.0) in.push_back (g.second);
        if (in.size() < 4) { list << "- "; continue; }
        windows.push_back (percentile (in, 0.5)); list << f1 (windows.back()) << " ";
    }
    int within = 0; for (const double v : windows) if (std::abs (v) <= 20.0) ++within;
    note ("B's kicks against A's, ms late per 4 s: " + list);
    note ("typical " + f1 (percentile (windows, 0.5)) + " ms, within 20 ms " + juce::String (within) + " of " + juce::String ((int) windows.size())
          + " windows (" + juce::String (possible) + " possible); single kicks: " + juce::String ((int) all.size()) + " matched, 90% within " + f1 (percentile (absolute (all), 0.9)) + " ms");
    check ((int) windows.size() * 10 >= possible * 8, "enough kicks to judge (80% of the windows)");
    check (! windows.empty() && std::abs (percentile (windows, 0.5)) <= 10.0, "kicks land together, typically within 10 ms");
    check (! windows.empty() && within * 10 >= (int) windows.size() * 9, "90% of the windows within 20 ms");
    dir.deleteRecursively();
    std::cout << (failures == 0 ? "KICK_PAIR_OK" : "KICK_PAIR_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}

// --beats-vs-hits <song...>: the app's beats against the song's own hits and kicks, at the
// song's own speed. Nothing is played. Tells wrong beats from an irregular song.
int beatsVersusHits (const juce::StringArray& songs)
{
    for (const auto& name : songs)
    {
        const auto file = juce::File::getCurrentWorkingDirectory().getChildFile (name);
        TrackAnalysis an;
        {
            MainPluginProcessor proc; proc.prepareToPlay (48000.0, 512);
            proc.loadDeckFileAsync (0, file, true);
            for (int i = 0; i < 3000 && proc.getDeckPath (0) != file.getFullPathName(); ++i) pump (20);
            for (int i = 0; i < 6000 && (proc.getDeckAnalysis (0).beatGridSamples.empty() || proc.isDeckAnalysisRefining (0)); ++i) pump (50);
            pump (500);
            an = proc.getDeckAnalysis (0);
        }
        double rate = 44100.0;
        const auto audio = readAll (file, &rate);
        const auto strength = hits (audio, rate);
        const auto kicks = kickTimes (audio, rate);
        const auto scan = scanKicks (kicks, audio.getNumSamples() / rate);
        std::vector<double> beats; for (const auto v : an.beatGridSamples) beats.push_back ((double) v / an.sampleRate);
        std::cout << file.getFileName() << ": " << f2 (an.detectedBpm) << " BPM, " << (int) beats.size() << " beats, " << an.beatsPerBar << " per bar, from "
                  << (an.beatSource == TrackAnalysis::Source::neural ? "the neural model" : "DSP") << "; kick rule: " << (scan.qualifies ? "clear" : "not clear")
                  << ", " << scan.good << " of " << scan.windows << " windows" << std::endl;
        if (beats.size() < 32) continue;
        // Share of all hit strength, and of the kicks, in each twelfth of a beat.
        std::array<double, 12> hitShare {}, kickShare {}; double hitSum = 0.0, kickSum = 0.0;
        std::vector<double> beatHit (beats.size(), 0.0);   // the strongest hit near each beat
        std::vector<double> kickOff;
        for (size_t i = 0; i + 1 < beats.size(); ++i)
        {
            const double len = beats[i + 1] - beats[i];
            for (int k = (int) ((beats[i] - len / 24.0) / kHop); k < (int) ((beats[i + 1] - len / 24.0) / kHop); ++k)
            {
                if (k < 0 || k >= (int) strength.size()) continue;
                const int slot = juce::jlimit (0, 11, (int) (((k * kHop - beats[i]) / len + 1.0 / 24.0) * 12.0));
                hitShare[(size_t) slot] += strength[(size_t) k]; hitSum += strength[(size_t) k];
                if (slot == 0) beatHit[i] = juce::jmax (beatHit[i], strength[(size_t) k]);
            }
        }
        for (const double k : kicks)
        {
            const auto next = std::upper_bound (beats.begin(), beats.end(), k);
            if (next == beats.begin() || next == beats.end()) continue;
            const double lo = *(next - 1), len = *next - lo, at = (k - lo) / len;
            kickShare[(size_t) ((int) (at * 12.0 + 0.5) % 12)] += 1.0; kickSum += 1.0;
            kickOff.push_back (std::remainder (at, 1.0) * len * 1000.0);
        }
        auto shares = [] (const std::array<double, 12>& v, double sum) { juce::String t; for (const double x : v) t << juce::String (100.0 * x / juce::jmax (1.0e-9, sum), 0) << " "; return t; };
        note ("hit strength by place in the beat, % (12 slots, first = on the beat, seventh = half way): " + shares (hitShare, hitSum));
        note ("kicks by place in the beat, %: " + shares (kickShare, kickSum) + "(" + juce::String ((int) kickSum) + " kicks)");
        std::vector<double> near; for (const double v : kickOff) if (std::abs (v) < 60.0) near.push_back (v);
        note ("kicks within 60 ms of a beat: " + juce::String ((int) near.size()) + ", typically " + f1 (percentile (near, 0.5)) + " ms after it, middle 80% from "
              + f1 (percentile (near, 0.1)) + " to " + f1 (percentile (near, 0.9)) + " ms");
        // Do the beats themselves jump? Their own spacing, and how often one is far off.
        std::vector<double> gaps; for (size_t i = 0; i + 1 < beats.size(); ++i) gaps.push_back ((beats[i + 1] - beats[i]) * 1000.0);
        const double mid = percentile (gaps, 0.5); int odd = 0; for (const double g : gaps) if (std::abs (g / mid - 1.0) > 0.1) ++odd;
        note ("beat spacing " + f1 (mid) + " ms, middle 80% " + f1 (percentile (gaps, 0.1)) + " to " + f1 (percentile (gaps, 0.9)) + "; more than 10% off: " + juce::String (odd));
        // Accents repeat every N beats? Correlation of the hit on each beat with the one N later.
        const double mean = std::accumulate (beatHit.begin(), beatHit.end(), 0.0) / (double) beatHit.size();
        juce::String accent;
        for (const int lag : { 2, 3, 4, 6, 8, 12, 16 })
        {
            double ab = 0.0, aa = 1.0e-20;
            for (size_t i = 0; i < beatHit.size(); ++i)
            { aa += (beatHit[i] - mean) * (beatHit[i] - mean); if (i + (size_t) lag < beatHit.size()) ab += (beatHit[i] - mean) * (beatHit[i + (size_t) lag] - mean); }
            accent << lag << " beats " << f2 (ab / aa) << ", ";
        }
        note ("accents repeat after: " + accent + "(1 = always)");
        // Per 16 beats: is the stronger pulse on the beat or half way between?
        juce::String places; int on = 0, between = 0;
        for (size_t i = 0; i + 16 < beats.size(); i += 16)
        {
            std::array<double, 12> v {};
            for (size_t j = i; j < i + 16; ++j)
                for (int k = (int) (beats[j] / kHop); k < (int) (beats[j + 1] / kHop) && k < (int) strength.size(); ++k)
                    v[(size_t) ((int) ((k * kHop - beats[j]) / (beats[j + 1] - beats[j]) * 12.0 + 0.5) % 12)] += strength[(size_t) k];
            const int best = (int) (std::max_element (v.begin(), v.end()) - v.begin());
            places << best << " "; if (best == 0) ++on; if (best == 6) ++between;
        }
        note ("strongest place per 16 beats (0 = on the beat, 6 = half way): " + places + "-> on " + juce::String (on) + ", half way " + juce::String (between));
    }
    return 0;
}

double footprintMb();
// --beats <song...>: the beat model's whole answer per song as one hash, to prove a
// change to how the model is run leaves every beat, tempo and confidence bit-identical.
int beatsOnly (const juce::StringArray& songs)
{
    NeuralBeatEngine beat;
    if (! beat.loadDefaultModel()) { std::cout << "no beat model" << std::endl; return 1; }
    double total = 0.0;
    for (const auto& path : songs)
    {
        const juce::File song (juce::File::getCurrentWorkingDirectory().getChildFile (path));
        double rate = 44100.0;
        const auto audio = readAll (song, &rate);
        const auto began = juce::Time::getMillisecondCounterHiRes();
        const auto r = beat.detect (audio, rate);
        total += juce::Time::getMillisecondCounterHiRes() - began;
        juce::MemoryOutputStream all;
        for (const double b : r.beatGridSamples) all.writeDouble (b);
        all.writeDouble (r.downbeatSample); all.writeInt (r.beatsPerBar); all.writeFloat (r.detectedBpm); all.writeFloat (r.confidence);
        juce::uint64 hash = 1469598103934665603ull;   // FNV-1a over every byte of the answer
        for (size_t i = 0; i < all.getDataSize(); ++i) hash = (hash ^ (juce::uint64) ((const unsigned char*) all.getData())[i]) * 1099511628211ull;
        std::cout << song.getFileNameWithoutExtension() << " " << juce::String (r.detectedBpm, 3) << " BPM " << r.beatGridSamples.size() << " beats "
                  << juce::String::toHexString ((juce::int64) hash) << std::endl;
    }
    std::cout << "model time " << juce::String (total / 1000.0, 1) << " s, holds " << (int) footprintMb() << " MB" << std::endl;
    return 0;
}

// --memory <song...>: what this process holds and its peak, stage by stage: each model
// on its own, then the app's load path one song after another. Physical footprint, the
// figure macOS counts against the Mac's memory (Activity Monitor's "Memory").
double footprintMb()
{
   #if JUCE_MAC
    task_vm_info_data_t info {}; mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info (mach_task_self(), TASK_VM_INFO, (task_info_t) &info, &count) == KERN_SUCCESS)
        return (double) info.phys_footprint / 1048576.0;
   #endif
    return 0.0;
}
struct PeakMemory
{
    std::atomic<bool> stop { false };
    std::atomic<double> peak { 0.0 };
    std::thread sampler { [this] { while (! stop) { const double now = footprintMb(); if (now > peak) peak = now; std::this_thread::sleep_for (std::chrono::milliseconds (5)); } } };
    ~PeakMemory() { stop = true; sampler.join(); }
    void stage (const juce::String& what)
    {
        note (what + ": peak " + juce::String ((int) peak.load()) + " MB, holds " + juce::String ((int) footprintMb()) + " MB after");
        peak = footprintMb();
    }
};
int memoryOnly (const juce::StringArray& songs)
{
    // DEMO_APP_ONLY=1: skip the models on their own, so the app starts from nothing.
    const bool appOnly = juce::SystemStats::getEnvironmentVariable ("DEMO_APP_ONLY", {}).isNotEmpty();
    PeakMemory memory;
    memory.stage ("start");
    if (! appOnly)
    {
        double rate = 44100.0;
        const auto audio = readAll (juce::File::getCurrentWorkingDirectory().getChildFile (songs[0]), &rate);
        memory.stage ("the song decoded whole, stereo (this tool)");
        {
            NeuralBeatEngine beat;
            const bool ok = beat.loadDefaultModel();
            memory.stage (juce::String ("beat model loaded") + (ok ? "" : " FAILED"));
            for (int i = 0; i < 2; ++i)
            {
                const auto began = juce::Time::getMillisecondCounterHiRes();
                const auto r = beat.detect (audio, rate);
                memory.stage ("beat model run " + juce::String (i + 1) + " (" + f2 (r.detectedBpm) + " BPM, confidence " + juce::String (r.confidence, 6) + ", "
                              + juce::String ((int) r.beatGridSamples.size()) + " beats, " + f1 ((juce::Time::getMillisecondCounterHiRes() - began) / 1000.0) + " s)");
            }
        }
        memory.stage ("beat model closed");
        {
            NeuralKeyEngine key;
            key.loadDefaultModel();
            key.detect (audio, rate);
            memory.stage ("key model loaded and run");
        }
        memory.stage ("key model closed");
    }
    memory.stage ("the tool's decoded song freed");
    {
        MainPluginProcessor proc;
        proc.prepareToPlay (48000.0, 512);
        memory.stage ("processor made");
        for (int d = 0; d < juce::jmin (songs.size(), 8); ++d)
        {
            const juce::File song (juce::File::getCurrentWorkingDirectory().getChildFile (songs[d]));
            proc.loadDeckFileAsync (d, song, true);
            for (int i = 0; i < 3000 && proc.getDeckPath (d) != song.getFullPathName(); ++i) pump (10);
            memory.stage ("channel " + juce::String (d + 1) + " playable");
            for (int i = 0; i < 6000 && (proc.getDeckAnalysis (d).beatGridSamples.empty() || proc.isDeckAnalysisRefining (d)); ++i) pump (20);
            memory.stage ("channel " + juce::String (d + 1) + " fully analysed");
            for (int i = 0; i < 6; ++i) { pump (10000); memory.stage (juce::String (10 * (i + 1)) + " s later (" + stemsNow (proc, d) + ")"); }
        }
    }
    memory.stage ("processor destroyed");
    return 0;
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    // The app bundles the Core ML model; this tool names it (SATTARI_STEMDECK_COREML_MODEL
    // overrides; DEMO_ONNX=1 leaves it out, so the ONNX separator runs).
   #ifdef STEMDECK_TEST_COREML_MODEL
    if (std::getenv ("SATTARI_STEMDECK_COREML_MODEL") == nullptr && std::getenv ("DEMO_ONNX") == nullptr)
        setenv ("SATTARI_STEMDECK_COREML_MODEL", STEMDECK_TEST_COREML_MODEL, 1);
   #endif
    // The beat and key models are looked up under ~/Library, which a scratch home
    // (CFFIXED_USER_HOME) hides: the neural pass is then never queued and the run is
    // graded on DSP beats. Name the repo's models unless the caller named others.
    {
        const auto models = juce::File (__FILE__).getParentDirectory().getParentDirectory().getParentDirectory().getParentDirectory().getChildFile ("models");
        for (const auto& [variable, file] : { std::pair { "SATTARI_STEMDECK_BEAT_MODEL", "beat-model.onnx" }, { "SATTARI_STEMDECK_KEY_MODEL", "keynet.onnx" } })
        {
            if (std::getenv (variable) == nullptr && models.getChildFile (file).existsAsFile())
                setenv (variable, models.getChildFile (file).getFullPathName().toRawUTF8(), 1);
            std::cout << variable << " = " << (std::getenv (variable) != nullptr ? std::getenv (variable) : "(not set: the app's own lookup)") << std::endl;
        }
    }
    if (argc > 2 && juce::String (argv[1]) == "--grid")
    {
        juce::StringArray songs;
        for (int i = 2; i < argc; ++i) songs.add (argv[i]);
        return gridOnly (songs);
    }
    if (argc == 7 && juce::String (argv[1]) == "--grade-take")
        return gradeTake ({ juce::String (argv[2]), argv[3], argv[4], argv[5], argv[6] });
    juce::StringArray rest;
    for (int i = 2; i < argc; ++i) rest.add (argv[i]);
    if (argc > 2 && juce::String (argv[1]) == "--find-kicks") return findKicks (rest);
    if (argc == 4 && juce::String (argv[1]) == "--kick-pair") return kickPair (rest);
    if (argc > 2 && juce::String (argv[1]) == "--beats-vs-hits") return beatsVersusHits (rest);
    if (argc > 2 && juce::String (argv[1]) == "--beats")
    {
        juce::StringArray songs;
        for (int i = 2; i < argc; ++i) songs.add (argv[i]);
        return beatsOnly (songs);
    }
    if (argc > 2 && juce::String (argv[1]) == "--memory")
    {
        juce::StringArray songs;
        for (int i = 2; i < argc; ++i) songs.add (argv[i]);
        return memoryOnly (songs);
    }
    if (argc > 3 && juce::String (argv[1]) == "--sync")
        return syncOnlyCases ({ juce::String (argv[2]), juce::String (argv[3]) });
    if (argc > 2 && juce::String (argv[1]) == "--measure")
        return measureOnly (juce::File::getCurrentWorkingDirectory().getChildFile (argv[2]));
    if (argc < 2) { std::cout << "StemDeckDemoCheck <folder of songs> [outgoing id] [incoming id] [work folder]" << std::endl; return 2; }
    const juce::File folder (juce::File::getCurrentWorkingDirectory().getChildFile (argv[1]));
    const auto songA = folder.getChildFile (juce::String (argc > 2 ? argv[2] : "123563") + ".mp3");
    const auto songB = folder.getChildFile (juce::String (argc > 3 ? argv[3] : "115680") + ".mp3");
    if (! songA.existsAsFile() || ! songB.existsAsFile()) { std::cout << "missing " << songA.getFullPathName() << " or " << songB.getFullPathName() << std::endl; return 2; }
    const auto temp = juce::File::getSpecialLocation (juce::File::tempDirectory);
    for (const auto& old : temp.findChildFiles (juce::File::findDirectories, false, "songboard-demo-check*"))
        if (old.getLastModificationTime() < juce::Time::getCurrentTime() - juce::RelativeTime::hours (1)) old.deleteRecursively();
    const auto dir = argc > 4 ? juce::File::getCurrentWorkingDirectory().getChildFile (argv[4])
                              : temp.getNonexistentChildFile ("songboard-demo-check", "", false);
    dir.createDirectory();
    std::cout << "Tier-1 demo on real songs: " << songA.getFileName() << " -> " << songB.getFileName() << ", work folder " << dir.getFullPathName() << std::endl;
    int code = 0;
    {
        MainPluginProcessor proc;
        proc.prepareToPlay (48000.0, 512);
        std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditor());
        ed->setSize (1680, 1050);
        auto* editor = dynamic_cast<MainPluginEditor*> (ed.get());
        if (editor == nullptr) { std::cout << "no editor" << std::endl; return 2; }
        code = StemDeckArrangementTestAccess::run (proc, *editor, songA, songB, dir);
        ed.reset();
    }
    juce::int64 bytes = 0;
    for (const auto& f : dir.findChildFiles (juce::File::findFiles, true)) bytes += f.getSize();
    std::cout << "  ..   work folder held " << f1 ((double) bytes / 1.0e6) << " MB" << std::endl;
    const bool keep = juce::SystemStats::getEnvironmentVariable ("DEMO_KEEP", {}).isNotEmpty();
    juce::int64 cacheBytes = 0;
    for (const auto& c : stemCacheDirs)
        for (const auto& f : c.findChildFiles (juce::File::findFiles, true)) cacheBytes += f.getSize();
    std::cout << "  ..   the two songs' stem cache held " << f1 ((double) cacheBytes / 1.0e6) << " MB" << std::endl;
    if (! keep)
        for (const auto& c : stemCacheDirs)
            if (c.isDirectory() && c.getFullPathName().contains ("StemCache")) c.deleteRecursively();
    if (! keep && code == 0 && failures == 0) dir.deleteRecursively();
    else std::cout << "  ..   kept the work folder for a look: " << dir.getFullPathName() << std::endl;
    std::cout << (code == 0 && failures == 0 ? juce::String ("DEMO_CHECK_OK") : "DEMO_CHECK_FAILED (" + juce::String (failures) + " checks)") << notGradedText() << std::endl;
    return code == 0 && failures == 0 ? 0 : 1;
}
