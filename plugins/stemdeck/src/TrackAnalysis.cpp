#include "TrackAnalysis.h"
#include <sattari_audio_core/SattariHpcpChroma.h>
#include <sattari_audio_core/SattariKeyDetector.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace
{
constexpr std::array<const char*, 12> noteNames { "C", "C#/Db", "D", "D#/Eb", "E", "F", "F#/Gb", "G", "G#/Ab", "A", "A#/Bb", "B" };

// Multiband spectral-flux onset envelope: log-compressed magnitude flux summed
// across bins with a low(kick)/high(hat)-emphasising band weighting. Far more
// robust to timbre than the old mono energy difference — captures kick and hat
// onsets that a single broadband energy measure smears together.
constexpr int kOnsetFftOrder = 11;              // 2048-point
// Where value i of the envelope is in the audio: the centre of the window it was
// measured in, less i hops. Value 0 is the second window (flux needs one before it).
// Positions used to be plain i * hop, so every DSP beat came out early: 23-37 ms
// against the attacks in real songs (30 FMAK songs), 42 ms on a click track.
constexpr int onsetTimeOffset (int hopSize) { return hopSize + (1 << kOnsetFftOrder) / 2; }

std::vector<float> makeOnsetEnvelope (const juce::AudioBuffer<float>& audio, int hopSize)
{
    std::vector<float> envelope;
    const int n = audio.getNumSamples();
    if (n <= hopSize || audio.getNumChannels() <= 0)
        return envelope;

    constexpr int fftOrder = kOnsetFftOrder;
    constexpr int fftSize  = 1 << fftOrder;
    const int     numBins  = fftSize / 2 + 1;
    juce::dsp::FFT fft (fftOrder);

    // Mono downmix.
    std::vector<float> mono ((size_t) n, 0.0f);
    const int ch = audio.getNumChannels();
    for (int c = 0; c < ch; ++c)
    {
        const auto* d = audio.getReadPointer (c);
        for (int i = 0; i < n; ++i) mono[(size_t) i] += d[i] / (float) ch;
    }

    std::vector<float> win ((size_t) fftSize);
    for (int i = 0; i < fftSize; ++i)
        win[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (fftSize - 1));

    std::vector<float> prevMag ((size_t) numBins, 0.0f);
    std::vector<float> fftData ((size_t) (2 * fftSize), 0.0f);

    envelope.reserve ((size_t) (n / hopSize + 1));
    bool first = true;
    for (int start = 0; start + fftSize <= n; start += hopSize)
    {
        std::fill (fftData.begin(), fftData.end(), 0.0f);
        for (int i = 0; i < fftSize; ++i)
            fftData[(size_t) i] = mono[(size_t) (start + i)] * win[(size_t) i];
        fft.performRealOnlyForwardTransform (fftData.data());

        float flux = 0.0f;
        for (int k = 0; k < numBins; ++k)
        {
            const float re  = fftData[(size_t) (2 * k)];
            const float im  = fftData[(size_t) (2 * k + 1)];
            const float mag = std::log1p (std::sqrt (re * re + im * im));   // log-compressed
            const float diff = mag - prevMag[(size_t) k];
            if (! first && diff > 0.0f)
            {
                const float bandFrac = (float) k / (float) numBins;
                const float w = bandFrac < 0.15f ? 1.4f    // kick band
                              : bandFrac > 0.60f ? 1.1f    // hats / snap
                                                 : 0.9f;
                flux += diff * w;
            }
            prevMag[(size_t) k] = mag;
        }
        if (! first) envelope.push_back (flux);
        first = false;
    }

    // Normalise to unit max so downstream thresholds/tempo are scale-invariant.
    float mx = 1.0e-9f;
    for (float v : envelope) mx = juce::jmax (mx, v);
    for (float& v : envelope) v /= mx;
    return envelope;
}

// Autocorrelation of the onset envelope, weighted by a log-Gaussian tempo prior
// (centred ~125 BPM) to bias toward the perceptually likely tempo, then an
// explicit octave-error guard that scores {bpm, 2x, 0.5x} by a comb over tempo
// multiples and keeps the strongest musically-sane candidate.
thread_local TempoGuardDiagnostics tempoGuardDiagnostics;

float estimateTempoFromOnsets (const std::vector<float>& env, double sampleRate, int hopSize)
{
    tempoGuardDiagnostics = {};
    if (env.size() < 16 || sampleRate <= 0.0 || hopSize <= 0)
        return 0.0f;

    const double framesPerSec = sampleRate / (double) hopSize;
    auto bpmToLag = [&] (double bpm) { return juce::jmax (1, (int) std::round (framesPerSec * 60.0 / bpm)); };
    auto lagToBpm = [&] (int lag)    { return framesPerSec * 60.0 / (double) lag; };
    auto prior    = [] (double bpm)  { const double l = std::log2 (bpm / 125.0); return std::exp (-0.5 * l * l / (0.45 * 0.45)); };

    const int minLag = bpmToLag (210.0);
    const int maxLag = juce::jmin ((int) env.size() - 1, bpmToLag (55.0));
    if (maxLag <= minLag) return 0.0f;

    std::vector<double> ac ((size_t) (maxLag + 1), 0.0);
    for (int lag = minLag; lag <= maxLag; ++lag)
    {
        double s = 0.0;
        for (size_t i = (size_t) lag; i < env.size(); ++i)
            s += (double) env[i] * (double) env[i - (size_t) lag];
        ac[(size_t) lag] = s;
    }

    double best = -1.0; int bestLag = 0;
    for (int lag = minLag; lag <= maxLag; ++lag)
    {
        const double score = ac[(size_t) lag] * prior (lagToBpm (lag));
        if (score > best) { best = score; bestLag = lag; }
    }
    if (bestLag <= 0 || best <= 1.0e-9) return 0.0f;

    // Sub-lag period. lagToBpm (bestLag) is quantised to 60*fps/k - at hop 512 /
    // 44.1 kHz that is 126.05 or 129.20, never 128. Measured on real music (FMAK,
    // 2026-12-06): every DSP tempo sat on that lattice. Refine with the parabolic
    // vertex of the autocorrelation peak at k*lag for k = 1..8 and fit the period
    // through the origin (P = sum k*v_k / sum k^2): the k-th peak carries the
    // same absolute error as the first, so it pins the period k times tighter.
    // Mean products (not sums) so the falling overlap does not bias long lags.
    auto meanProduct = [&] (int lag) -> double
    {
        if (lag <= 0 || lag >= (int) env.size()) return 0.0;
        double sum = 0.0;
        for (size_t i = (size_t) lag; i < env.size(); ++i)
            sum += (double) env[i] * (double) env[i - (size_t) lag];
        return sum / (double) (env.size() - (size_t) lag);
    };
    double weightedVertex = 0.0, weightSquares = 0.0;
    for (int k = 1; k <= 8; ++k)
    {
        const int centre = k * bestLag;
        const int radius = juce::jmax (1, k / 2 + 1);
        if (centre + radius + 1 >= (int) env.size() / 2) break;
        int peak = centre;
        double peakValue = meanProduct (centre);
        for (int lag = centre - radius; lag <= centre + radius; ++lag)
        {
            const double v = meanProduct (lag);
            if (v > peakValue) { peakValue = v; peak = lag; }
        }
        const double a = meanProduct (peak - 1), c = meanProduct (peak + 1);
        const double curvature = a - 2.0 * peakValue + c;
        const double vertex = (double) peak + (curvature < -1.0e-15 ? juce::jlimit (-0.5, 0.5, 0.5 * (a - c) / curvature) : 0.0);
        weightedVertex += (double) k * vertex;
        weightSquares += (double) (k * k);
    }
    const double period = weightSquares > 0.0 ? weightedVertex / weightSquares : (double) bestLag;
    const double baseBpm = (period > 0.5 * bestLag && period < 1.5 * bestLag)
                         ? framesPerSec * 60.0 / period
                         : lagToBpm (bestLag);

    // Octave-error guard via per-beat SALIENCE: the true (kick-defined) tempo lands
    // its beats on the strong onsets, so its best-phase average onset energy per
    // beat is higher than the double tempo (which alternates kick/weak-offbeat).
    // Weighted by the perceptual prior to break ties (e.g. 174 DnB vs 87).
    // The comb steps by the FRACTIONAL period. It used to step by bpmToLag (bpm),
    // a whole frame count: at 174 BPM that is 30 frames for a 29.70-frame beat, so
    // the comb walked ~17 frames off the kicks over 20 s, the true tempo lost its
    // salience and 87 won. Same quantisation family as the lag bug above.
    auto salience = [&] (double bpm) -> double
    {
        const double P = framesPerSec * 60.0 / bpm;
        if (P < 2.0) return 0.0;
        const double step = P / 16.0;
        double bestAvg = 0.0;
        for (double ph = 0.0; ph < P; ph += step)
        {
            double s = 0.0; int c = 0;
            for (double f = ph; f < (double) env.size() - 1.0; f += P)
            {
                const auto i = (size_t) f;
                // a beat lands on the stronger of the two frames it falls between
                s += (double) juce::jmax (env[i], env[i + 1]);
                ++c;
            }
            if (c > 0) bestAvg = juce::jmax (bestAvg, s / (double) c);
        }
        return bestAvg;
    };

    double bestBpm = baseBpm, bestScore = -1.0;
    for (double cand : { baseBpm, baseBpm * 2.0, baseBpm * 0.5 })
    {
        if (cand < 55.0 || cand > 210.0) continue;
        const double sc = salience (cand) * prior (cand);
        if (sc > bestScore) { bestScore = sc; bestBpm = cand; }
    }

    // 3:2 as well as 2:1. On GiantSteps (2026-12-07) DSP reported exactly 2/3 of
    // the tempo on 11 of 36 tracks (116.67 for drum & bass at 175): the
    // autocorrelation peaks at the dotted-beat lag of a breakbeat, and a guard that
    // only tries x2 / x0.5 can never get back from a ternary error.
    // The ternary move is judged on salience ALONE. The prior is a 2:1 tie-breaker;
    // a 3:2 step is 0.585 octaves, so with the prior a clean 174 click track was
    // pulled to 116 (measured). Neither comb nests in the other, so their
    // per-beat salience is directly comparable.
    // UPWARD ONLY. Allowing x2/3 as well moved 7 correct four-on-the-floor tracks
    // down to 2/3 (120 -> 80, 95 -> 63) while fixing the breakbeat ones: a net
    // gain that was a coin flip per track. Every observed ternary error was the
    // autocorrelation locking to the dotted-beat lag, which reads LOW; none read
    // high, so the guard only corrects in that direction.
    //
    // Two bands, fitted on the 657-track GiantSteps Tempo set (2026-12-08). Up to
    // 180 BPM a weaker margin (0.8) is enough: that is where drum & bass read at
    // 2/3 tempo lands. Above 180 the original strict margin (1.05) stays. A
    // single 0.8 / 180 rule scored nearly as well on that all-EDM set, but
    // dropping the upper band cut three FMAK (non-EDM) tracks to 2/3 of their
    // previous tempo, so do not simplify this back to one band. Candidate rules
    // can be scored offline from the corpus gate's dspTempoGuard fields.
    auto& diag = tempoGuardDiagnostics;
    diag.autocorrBpm = baseBpm;
    diag.binaryBpm = bestBpm;
    diag.salience = salience (bestBpm);
    diag.salienceUp = salience (bestBpm * 1.5);
    diag.salienceDown = salience (bestBpm * 2.0 / 3.0);
    diag.salienceDouble = salience (bestBpm * 2.0);
    diag.salienceHalf = salience (bestBpm * 0.5);

    if (const double up = bestBpm * 1.5;
        (up <= 180.0 && diag.salienceUp > diag.salience * 0.8)
        || (up <= 210.0 && diag.salienceUp > diag.salience * 1.05))
        bestBpm = up;
    diag.finalBpm = bestBpm;
    return juce::jlimit (40.0f, 240.0f, (float) bestBpm);
}

// Moves each beat (in samples, on a whole onset frame) to the parabolic vertex of
// the local onset peak, when there is one: a beat the tracker bridged through a
// quiet passage has no peak and keeps its frame. Order is preserved.
void refineBeatsToOnsetPeaks (std::vector<double>& beats, const std::vector<float>& env, int hopSize)
{
    if (env.size() < 3 || hopSize <= 0) return;
    auto sorted = env;
    std::nth_element (sorted.begin(), sorted.begin() + (long) (sorted.size() / 2), sorted.end());
    const double median = sorted[sorted.size() / 2];
    const int last = (int) env.size() - 1;
    double previous = -1.0;
    for (auto& beat : beats)
    {
        const int f = juce::jlimit (0, last, (int) std::lround (beat / (double) hopSize));
        int peak = f;
        if (f > 0 && env[(size_t) (f - 1)] > env[(size_t) peak]) peak = f - 1;
        if (f < last && env[(size_t) (f + 1)] > env[(size_t) peak]) peak = f + 1;
        if (peak > 0 && peak < last && (double) env[(size_t) peak] > 2.0 * median)
        {
            const double a = env[(size_t) (peak - 1)], b = env[(size_t) peak], c = env[(size_t) (peak + 1)];
            const double curvature = a - 2.0 * b + c;
            const double offset = curvature < -1.0e-12 ? juce::jlimit (-0.5, 0.5, 0.5 * (a - c) / curvature) : 0.0;
            const double refined = ((double) peak + offset) * (double) hopSize;
            if (refined > previous) beat = refined;
        }
        previous = beat;
    }
}

// Dynamic-programming beat tracker (Ellis 2007): find the beat sequence that
// maximises onset strength at beats minus a penalty for deviating from the
// target period. Produces beats that lock to real onsets while holding tempo —
// far better than a rigid evenly-spaced grid. Returns beat positions in samples.
std::vector<double> trackBeats (const std::vector<float>& env, double sampleRate, int hopSize, float bpm)
{
    std::vector<double> beats;
    const int N = (int) env.size();
    if (N < 8 || bpm <= 1.0f || sampleRate <= 0.0) return beats;

    const double framesPerBeat = (sampleRate / (double) hopSize) * 60.0 / (double) bpm;
    if (framesPerBeat < 2.0) return beats;

    const double tightness = 100.0;
    const int wmin = juce::jmax (1, (int) std::floor (framesPerBeat * 0.5));
    const int wmax = (int) std::ceil (framesPerBeat * 2.0);

    std::vector<double> score ((size_t) N, 0.0);
    std::vector<int>    back  ((size_t) N, -1);
    for (int t = 0; t < N; ++t)
    {
        double bestPrevScore = 0.0; int bestPrev = -1;
        const int lo = juce::jmax (0, t - wmax);
        const int hi = t - wmin;
        for (int p = lo; p <= hi; ++p)
        {
            const double err = std::log ((double) (t - p) / framesPerBeat);
            const double s   = score[(size_t) p] - tightness * err * err;
            if (s > bestPrevScore) { bestPrevScore = s; bestPrev = p; }
        }
        score[(size_t) t] = (double) env[(size_t) t] + bestPrevScore;
        back[(size_t) t]  = bestPrev;
    }

    // Backtrace from the strongest cumulative score.
    int t = 0; double mx = -1.0;
    for (int i = 0; i < N; ++i) if (score[(size_t) i] > mx) { mx = score[(size_t) i]; t = i; }
    while (t >= 0) { beats.push_back ((double) t * (double) hopSize); t = back[(size_t) t]; }
    std::reverse (beats.begin(), beats.end());
    return beats;
}


// Local tempo curve: short-window autocorrelation of the onset envelope, searched
// within 15% of the global tempo (so it tracks accel/rit without octave or 3:2 jumps),
// then lightly smoothed. Flat for constant-tempo tracks.
std::vector<std::pair<double, float>> makeTempoCurve (const std::vector<float>& env, double sr, int hop, float globalBpm)
{
    std::vector<std::pair<double, float>> curve;
    const int N = (int) env.size();
    if (N < 16 || globalBpm <= 1.0f) return curve;

    const double framesPerSec = sr / (double) hop;
    const int winFrames = juce::jmax (8, (int) std::round (framesPerSec * 6.0));   // 6 s window
    const int hopFrames = juce::jmax (1, (int) std::round (framesPerSec * 1.0));   // 1 s step
    auto bpmToLag = [&] (double bpm) { return juce::jmax (1, (int) std::round (framesPerSec * 60.0 / bpm)); };
    auto lagToBpm = [&] (int lag)    { return framesPerSec * 60.0 / (double) lag; };
    // Within 15% of the song's tempo. The range was 0.6x-1.4x, which takes in 2/3 and
    // 4/3: on a generated 120 BPM song with off-beat hats (StemDeckPerformSurface,
    // 2026-12-18) every window picked 80 BPM, so the tracker put a beat every 1.5 beats
    // while the song read 120, and Strict landed and the bar lines fell between kicks.
    // The global tempo already settles 3:2 and octave readings (estimateTempoFromOnsets).
    const int minLag = bpmToLag ((double) globalBpm * 1.15);
    const int maxLag = bpmToLag ((double) globalBpm / 1.15);

    for (int c = 0; c + winFrames / 2 < N; c += hopFrames)
    {
        const int end = juce::jmin (N, c + winFrames);
        double best = -1.0; int bestLag = 0;
        for (int lag = minLag; lag <= maxLag; ++lag)
        {
            double s = 0.0;
            for (int i = c + lag; i < end; ++i) s += (double) env[(size_t) i] * (double) env[(size_t) (i - lag)];
            if (s > best) { best = s; bestLag = lag; }
        }
        if (bestLag > 0)
            curve.push_back ({ (double) (c + winFrames / 2) * (double) hop,
                               (float) juce::jlimit (40.0, 240.0, lagToBpm (bestLag)) });
    }
    // Light 3-tap smoothing.
    if (curve.size() >= 3)
    {
        std::vector<float> sm (curve.size());
        for (size_t i = 0; i < curve.size(); ++i)
        {
            float s = 0.0f; int c2 = 0;
            for (int k = -1; k <= 1; ++k) { const int j = (int) i + k; if (j >= 0 && j < (int) curve.size()) { s += curve[(size_t) j].second; ++c2; } }
            sm[i] = s / (float) c2;
        }
        for (size_t i = 0; i < curve.size(); ++i) curve[i].second = sm[i];
    }
    return curve;
}

// Dynamic-programming beat tracker with a TIME-VARYING target period taken from
// the tempo curve — so it tracks tempo drift instead of fighting a single global
// tempo. Falls back to the constant-period tracker when the curve is empty.
std::vector<double> trackBeatsVariable (const std::vector<float>& env, double sr, int hop,
                                        const std::vector<std::pair<double, float>>& curve, float globalBpm)
{
    const int N = (int) env.size();
    if (N < 8 || globalBpm <= 1.0f) return {};
    if (curve.size() < 2) return trackBeats (env, sr, hop, globalBpm);

    const double framesPerSec = sr / (double) hop;
    auto periodAt = [&] (int frame) -> double
    {
        const double pos = (double) frame * (double) hop;
        float bpm = globalBpm;
        if (pos <= curve.front().first)      bpm = curve.front().second;
        else if (pos >= curve.back().first)  bpm = curve.back().second;
        else for (size_t i = 1; i < curve.size(); ++i)
            if (curve[i].first >= pos)
            {
                const double t = (pos - curve[i - 1].first) / juce::jmax (1.0, curve[i].first - curve[i - 1].first);
                bpm = curve[i - 1].second + (float) t * (curve[i].second - curve[i - 1].second);
                break;
            }
        return framesPerSec * 60.0 / (double) juce::jmax (1.0f, bpm);
    };

    const double tightness = 100.0;
    std::vector<double> score ((size_t) N, 0.0);
    std::vector<int>    back  ((size_t) N, -1);
    for (int t = 0; t < N; ++t)
    {
        const double period = periodAt (t);
        const int wmin = juce::jmax (1, (int) std::floor (period * 0.5));
        const int wmax = (int) std::ceil (period * 2.0);
        double bestPrev = 0.0; int bestP = -1;
        for (int p = juce::jmax (0, t - wmax); p <= t - wmin; ++p)
        {
            const double err = std::log ((double) (t - p) / period);
            const double s   = score[(size_t) p] - tightness * err * err;
            if (s > bestPrev) { bestPrev = s; bestP = p; }
        }
        score[(size_t) t] = (double) env[(size_t) t] + bestPrev;
        back[(size_t) t]  = bestP;
    }
    int t = 0; double mx = -1.0;
    for (int i = 0; i < N; ++i) if (score[(size_t) i] > mx) { mx = score[(size_t) i]; t = i; }
    std::vector<double> beats;
    while (t >= 0) { beats.push_back ((double) t * (double) hop); t = back[(size_t) t]; }
    std::reverse (beats.begin(), beats.end());
    return beats;
}

// Meter + downbeat: test beats-per-bar in {4,3} and every bar phase, choosing the
// grouping whose downbeats carry the most onset energy relative to the other beats
// (kick-on-1). Returns beats-per-bar; writes the winning downbeat beat-index.
int detectMeter (const std::vector<double>& beats, const std::vector<float>& env, int hop, int& downbeatIndexOut)
{
    downbeatIndexOut = 0;
    if (beats.size() < 6 || env.empty()) return 4;

    std::vector<float> strength (beats.size(), 0.0f);
    for (size_t i = 0; i < beats.size(); ++i)
    {
        const int f = (int) std::round (beats[i] / (double) hop);
        if (f >= 0 && f < (int) env.size()) strength[i] = env[(size_t) f];
    }

    int bestB = 4, bestPhase = 0; double bestRatio = -1.0;
    for (int B : { 4, 3 })
        for (int p = 0; p < B; ++p)
        {
            double down = 0.0, other = 0.0; int dc = 0, oc = 0;
            for (size_t i = 0; i < strength.size(); ++i)
            {
                if ((int) (i % (size_t) B) == p) { down += strength[i]; ++dc; }
                else                             { other += strength[i]; ++oc; }
            }
            const double da = dc ? down / dc : 0.0;
            const double oa = oc ? other / oc : 1.0e-9;
            const double ratio = da / (oa + 1.0e-9);
            if (ratio > bestRatio + 1.0e-6) { bestRatio = ratio; bestB = B; bestPhase = p; }
        }
    downbeatIndexOut = bestPhase;
    return bestB;
}

std::vector<double> findTransientAnchors (const std::vector<float>& onsetEnvelope, double sampleRate, int hopSize)
{
    std::vector<double> anchors;
    if (onsetEnvelope.size() < 3 || sampleRate <= 0.0)
        return anchors;

    float mean = 0.0f;
    for (float value : onsetEnvelope)
        mean += value;
    mean /= (float) onsetEnvelope.size();

    float variance = 0.0f;
    for (float value : onsetEnvelope)
        variance += (value - mean) * (value - mean);
    const float threshold = mean + std::sqrt (variance / (float) onsetEnvelope.size()) * 1.35f;
    const double minSpacingSamples = sampleRate * 0.10;
    double lastAnchor = -minSpacingSamples;

    for (size_t i = 1; i + 1 < onsetEnvelope.size(); ++i)
    {
        const float current = onsetEnvelope[i];
        if (current <= threshold || current < onsetEnvelope[i - 1] || current < onsetEnvelope[i + 1])
            continue;

        const double sample = (double) i * (double) hopSize;
        if (sample - lastAnchor >= minSpacingSamples)
        {
            anchors.push_back (sample);
            lastAnchor = sample;
        }

        if (anchors.size() >= 256)
            break;
    }

    return anchors;
}

std::vector<double> makeBeatGrid (double durationSamples, double sampleRate, float bpm, double downbeatSample)
{
    std::vector<double> beats;
    if (durationSamples <= 1.0 || sampleRate <= 0.0 || bpm <= 1.0f)
        return beats;

    const double beatLength = sampleRate * 60.0 / (double) bpm;
    if (beatLength <= 1.0)
        return beats;

    double firstBeat = downbeatSample;
    while (firstBeat > 0.0)
        firstBeat -= beatLength;
    for (double sample = firstBeat; sample < durationSamples; sample += beatLength)
        if (sample >= 0.0)
            beats.push_back (sample);

    return beats;
}
} // namespace

juce::String TrackAnalysis::keyName() const
{
    if (! hasKey())
        return "Unknown";

    return TrackAnalyzer::pitchClassName (keyPitchClass) + (keyIsMinor ? " minor" : " major");
}

juce::String TrackAnalyzer::pitchClassName (int pitchClass)
{
    return noteNames[(size_t) juce::jlimit (0, 11, pitchClass)];
}

int TrackAnalyzer::nearestSemitoneDelta (int fromPitchClass, int toPitchClass) noexcept
{
    if (fromPitchClass < 0 || toPitchClass < 0)
        return 0;

    int delta = (toPitchClass - fromPitchClass) % 12;
    if (delta > 6)
        delta -= 12;
    if (delta < -6)
        delta += 12;
    return delta;
}

float TrackAnalyzer::goertzelPower (const juce::AudioBuffer<float>& audio, int startSample, int numSamples,
                                    double sampleRate, double frequency)
{
    if (audio.getNumChannels() == 0 || numSamples <= 0 || sampleRate <= 0.0 || frequency <= 0.0)
        return 0.0f;

    const double omega = juce::MathConstants<double>::twoPi * frequency / sampleRate;
    const double coeff = 2.0 * std::cos (omega);
    double q0 = 0.0;
    double q1 = 0.0;
    double q2 = 0.0;

    const int last = juce::jmin (startSample + numSamples, audio.getNumSamples());
    const int channelCount = audio.getNumChannels();
    for (int i = startSample; i < last; ++i)
    {
        float sample = 0.0f;
        for (int ch = 0; ch < channelCount; ++ch)
            sample += audio.getSample (ch, i);
        sample /= (float) channelCount;

        const double window = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * (double) (i - startSample) / (double) juce::jmax (1, numSamples - 1));
        q0 = coeff * q1 - q2 + (double) sample * window;
        q2 = q1;
        q1 = q0;
    }

    return (float) juce::jmax (0.0, q1 * q1 + q2 * q2 - coeff * q1 * q2);
}

TempoGuardDiagnostics TrackAnalyzer::lastTempoGuardDiagnostics() noexcept { return tempoGuardDiagnostics; }

TrackAnalysis TrackAnalyzer::analyze (const juce::AudioBuffer<float>& audio, double sampleRate)
{
    TrackAnalysis result;
    if (audio.getNumSamples() <= 0 || audio.getNumChannels() <= 0 || sampleRate <= 0.0)
        return result;

    result.sampleRate = sampleRate;
    result.durationSeconds = (double) audio.getNumSamples() / sampleRate;

    double sumSquares = 0.0;
    int64_t count = 0;
    for (int ch = 0; ch < audio.getNumChannels(); ++ch)
    {
        const auto* data = audio.getReadPointer (ch);
        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            const double s = data[i];
            sumSquares += s * s;
        }
        count += audio.getNumSamples();
    }
    const double rms = count > 0 ? std::sqrt (sumSquares / (double) count) : 0.0;
    result.rmsDb = juce::Decibels::gainToDecibels ((float) rms, -100.0f);

    constexpr int onsetHopSize = 512;
    const auto onsetEnvelope = makeOnsetEnvelope (audio, onsetHopSize);
    result.detectedBpm = estimateTempoFromOnsets (onsetEnvelope, sampleRate, onsetHopSize);
    result.transientAnchorSamples = findTransientAnchors (onsetEnvelope, sampleRate, onsetHopSize);

    // Tempo curve (variable tempo) → DP beat tracker that follows drift → meter +
    // downbeat detection. Falls back to an even grid if tracking is thin.
    result.tempoCurve = makeTempoCurve (onsetEnvelope, sampleRate, onsetHopSize, result.detectedBpm);
    auto trackedBeats = trackBeatsVariable (onsetEnvelope, sampleRate, onsetHopSize, result.tempoCurve, result.detectedBpm);
    // From envelope positions to audio positions.
    const double shift = onsetTimeOffset (onsetHopSize), lengthSamples = (double) audio.getNumSamples();
    for (auto& anchor : result.transientAnchorSamples) anchor += shift;
    for (auto& point : result.tempoCurve) point.first += shift;
    const double firstTransient = result.transientAnchorSamples.empty() ? 0.0 : result.transientAnchorSamples.front();
    if (trackedBeats.size() >= 6)
    {
        // The DP tracker places beats on whole onset frames (11.6 ms at hop 512);
        // move each to the parabolic vertex of its onset peak.
        refineBeatsToOnsetPeaks (trackedBeats, onsetEnvelope, onsetHopSize);
        result.beatGridSamples = std::move (trackedBeats);
        int downbeatIndex = 0;
        result.beatsPerBar    = detectMeter (result.beatGridSamples, onsetEnvelope, onsetHopSize, downbeatIndex);
        for (auto& beat : result.beatGridSamples) beat += shift;
        while (result.beatGridSamples.size() > 1 && result.beatGridSamples.back() >= lengthSamples) result.beatGridSamples.pop_back();
        result.downbeatSample = result.beatGridSamples[(size_t) juce::jlimit (0, (int) result.beatGridSamples.size() - 1, downbeatIndex)];
    }
    else
    {
        result.downbeatSample  = firstTransient;
        result.beatsPerBar     = 4;
        result.beatGridSamples = makeBeatGrid ((double) audio.getNumSamples(), sampleRate, result.detectedBpm, result.downbeatSample);
    }

    // ── Key detection ─────────────────────────────────────────────────────────
    // Measured on 500 labelled GiantSteps tracks (core/tools/key_dataset_eval):
    // the CHROMA FRONT-END dominates, not the profile. A linear note-frequency
    // chroma scores ~9 % exact / 17 MIREX; the shared HPCP chromagram
    // (tuning-corrected + harmonic sum + spectral whitening) scores 38.8 % with
    // the same Krumhansl profile, and 45.2 % exact / 56.56 MIREX with Sha'ath —
    // the best profile on real audio. So we delegate to the SAME shared-core code
    // that evaluation scored, rather than reimplementing: StemDeck inherits that
    // measured behaviour by construction.
    //
    // NOTE: a trained model (NeuralKeyEngine + SattariKeyNet) overrides this when
    // installed; this is the always-available fallback.
    constexpr int kKeyFftOrder = 12;
    constexpr int kKeyFftSize  = 1 << kKeyFftOrder;   // 4096, matches the evaluator
    if (audio.getNumSamples() < kKeyFftSize)
        return result;

    {
        // Mono sum.
        const int n  = audio.getNumSamples();
        const int ch = juce::jmax (1, audio.getNumChannels());
        std::vector<float> mono ((size_t) n, 0.0f);
        for (int c = 0; c < ch; ++c)
        {
            const auto* d = audio.getReadPointer (c);
            for (int i = 0; i < n; ++i) mono[(size_t) i] += d[i];
        }
        for (auto& v : mono) v /= (float) ch;

        const double binHz = sampleRate / (double) kKeyFftSize;
        const int hop = kKeyFftSize / 2;

        juce::dsp::FFT keyFft (kKeyFftOrder);
        std::vector<float> hann ((size_t) kKeyFftSize);
        for (int i = 0; i < kKeyFftSize; ++i)
            hann[(size_t) i] = 0.5f - 0.5f * std::cos (2.0f * juce::MathConstants<float>::pi
                                                       * (float) i / (float) (kKeyFftSize - 1));
        std::vector<float> scratch ((size_t) (kKeyFftSize * 2), 0.0f);

        // EXACTLY the evaluator's fileChromaHpcp: ONE accumulator, reset once,
        // every frame accumulated into it, finish() once at the end. Do NOT switch
        // to per-frame finish + L1 + average — that is the *covariance* recipe used
        // for the neural feature, a different weighting that was not the 56.56 run.
        sattari::dsp::HpcpChromagram hpcp;
        hpcp.reset();
        for (int64_t start = 0; start == 0 || start + kKeyFftSize <= (int64_t) n; start += hop)
        {
            for (int i = 0; i < kKeyFftSize; ++i)
            {
                const int64_t idx = start + i;
                const float s = (idx < (int64_t) n) ? mono[(size_t) idx] : 0.0f;
                scratch[(size_t) i] = s * hann[(size_t) i];
            }
            std::fill (scratch.begin() + kKeyFftSize, scratch.end(), 0.0f);
            keyFft.performFrequencyOnlyForwardTransform (scratch.data());
            hpcp.accumulate (scratch.data(), kKeyFftSize / 2 + 1, binHz);
            if (start + kKeyFftSize > (int64_t) n) break;
        }
        double chroma[12] = {};
        hpcp.finish (chroma);

        // Sha'ath profiles — top MIREX on real audio in the same evaluation.
        const auto kr = sattari::dsp::detail::detectKeyWithProfiles (
                            chroma, sattari::dsp::detail::kShaathMajor,
                                    sattari::dsp::detail::kShaathMinor);
        if (kr.valid)
        {
            result.keyPitchClass = kr.root;
            result.keyIsMinor    = kr.minor;
            result.keyConfidence = juce::jlimit (0.0f, 1.0f, (float) kr.confidence);
        }
    }

    return result;
}
