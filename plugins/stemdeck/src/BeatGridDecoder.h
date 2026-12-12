#pragma once

// Tempo-state beat decoder used after the neural model's frame activations.
//
// Each state represents "a beat at frame t with period p".  The Viterbi path
// balances neural activation (emission probability), a global tempo prior, and
// gradual period transitions.  Unlike threshold peak-picking, the state path
// remains defined through quiet intros and breakdowns; unlike a fixed-period
// grid, it can follow genuine tempo drift without jumping at individual peaks.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace stemdeck
{
struct BeatGridDecoder
{
    struct Result
    {
        std::vector<int> frames;      // decoded beat frames (the Viterbi path)
        std::vector<double> positions; // the same beats refined to fractional frames
        double bpm = 0.0;
        double confidence = 0.0;
        int referencePeriodFrames = 0;

        explicit operator bool() const noexcept { return frames.size() >= 4 && bpm > 0.0; }
    };

    static Result decode (const std::vector<float>& activation,
                          double framesPerSecond,
                          double minimumBpm = 60.0,
                          double maximumBpm = 200.0)
    {
        Result result;
        const int frameCount = (int) activation.size();
        if (frameCount < 16 || framesPerSecond <= 0.0
            || minimumBpm <= 0.0 || maximumBpm <= minimumBpm)
            return result;

        auto sorted = activation;
        std::sort (sorted.begin(), sorted.end());
        const double median = sorted[sorted.size() / 2];
        const double upper = sorted[sorted.size() * 9 / 10];
        const double scale = std::max (0.04, upper - median);
        if ((double) sorted.back() - median < 0.015)
            return result; // no evidence: do not manufacture a grid from silence

        const int minPeriod = std::max (1, (int) std::floor (framesPerSecond * 60.0 / maximumBpm));
        const int maxPeriod = std::max (minPeriod + 1,
                                        (int) std::ceil (framesPerSecond * 60.0 / minimumBpm));
        const int periodCount = maxPeriod - minPeriod + 1;

        // Normalised autocorrelation supplies a broad global prior.  Subtracting
        // the median keeps quiet backgrounds from winning merely by duration.
        int referencePeriod = 0;
        double bestCorrelation = -std::numeric_limits<double>::infinity();
        for (int period = minPeriod; period <= maxPeriod; ++period)
        {
            double cross = 0.0, leftEnergy = 0.0, rightEnergy = 0.0;
            for (int frame = period; frame < frameCount; ++frame)
            {
                const double a = std::max (0.0, (double) activation[(size_t) frame] - median);
                const double b = std::max (0.0, (double) activation[(size_t) (frame - period)] - median);
                cross += a * b;
                leftEnergy += a * a;
                rightEnergy += b * b;
            }
            const double normalised = cross / std::sqrt (std::max (1.0e-12, leftEnergy * rightEnergy));
            const double bpm = 60.0 * framesPerSecond / (double) period;
            const double tieBreak = 0.015 * std::exp (-0.5 * std::pow (std::log2 (bpm / 120.0) / 1.5, 2.0));
            if (normalised + tieBreak > bestCorrelation)
            {
                bestCorrelation = normalised + tieBreak;
                referencePeriod = period;
            }
        }
        if (referencePeriod <= 0)
            return result;

        const auto index = [periodCount, minPeriod] (int frame, int period)
        {
            return (size_t) frame * (size_t) periodCount + (size_t) (period - minPeriod);
        };
        const size_t stateCount = (size_t) frameCount * (size_t) periodCount;
        constexpr float unreachable = -std::numeric_limits<float>::infinity();
        std::vector<float> scores (stateCount, unreachable);
        std::vector<short> previousPeriods (stateCount, (short) -1);

        const auto emission = [&] (int frame)
        {
            const double z = ((double) activation[(size_t) frame] - median) / scale;
            // Positive activations pull beats toward transients. A small negative
            // floor lets the timing model cross a breakdown instead of ending it.
            return (float) (1.8 * std::clamp (z, -0.35, 1.5));
        };

        for (int frame = 0; frame < frameCount; ++frame)
        {
            for (int period = minPeriod; period <= maxPeriod; ++period)
            {
                const size_t here = index (frame, period);
                const double globalDelta = (double) (period - referencePeriod)
                                         / (double) std::max (1, referencePeriod);
                const float globalPenalty = (float) (0.32 * globalDelta * globalDelta);

                // A path must begin near the track edge. That is what preserves a
                // musically useful grid through an activation-free ambient intro.
                if (frame < maxPeriod)
                    scores[here] = emission (frame) - globalPenalty;

                const int previousFrame = frame - period;
                if (previousFrame < 0)
                    continue;

                const int transitionRadius = std::max (2, (int) std::ceil (period * 0.12));
                const int lo = std::max (minPeriod, period - transitionRadius);
                const int hi = std::min (maxPeriod, period + transitionRadius);
                float best = unreachable;
                int bestPreviousPeriod = -1;
                for (int previousPeriod = lo; previousPeriod <= hi; ++previousPeriod)
                {
                    const float previous = scores[index (previousFrame, previousPeriod)];
                    if (! std::isfinite (previous))
                        continue;
                    const double delta = (double) (period - previousPeriod)
                                       / (double) std::max (1, previousPeriod);
                    const float candidate = previous - (float) (12.0 * delta * delta);
                    if (candidate > best)
                    {
                        best = candidate;
                        bestPreviousPeriod = previousPeriod;
                    }
                }
                if (bestPreviousPeriod >= 0)
                {
                    const float candidate = best + emission (frame) - globalPenalty;
                    if (candidate > scores[here])
                    {
                        scores[here] = candidate;
                        previousPeriods[here] = (short) bestPreviousPeriod;
                    }
                }
            }
        }

        // Require the path to reach the final beat-sized window. It may end just
        // before trailing ambience, but cannot select only an energetic excerpt.
        float bestTerminalScore = unreachable;
        int terminalFrame = -1, terminalPeriod = -1;
        const int terminalStart = std::max (0, frameCount - maxPeriod);
        for (int frame = terminalStart; frame < frameCount; ++frame)
            for (int period = minPeriod; period <= maxPeriod; ++period)
                if (scores[index (frame, period)] > bestTerminalScore)
                {
                    bestTerminalScore = scores[index (frame, period)];
                    terminalFrame = frame;
                    terminalPeriod = period;
                }
        if (terminalFrame < 0)
            return result;

        // The per-state periods along the path are deliberately NOT collected. They were,
        // and the only consumer was the confidence term below, which compared them against
        // intervals they had themselves produced — see the note there.
        std::vector<int> reverseFrames;
        int frame = terminalFrame, period = terminalPeriod;
        while (frame >= 0 && period >= minPeriod && period <= maxPeriod)
        {
            reverseFrames.push_back (frame);
            const int previousPeriod = (int) previousPeriods[index (frame, period)];
            if (previousPeriod < 0)
                break;
            frame -= period;
            period = previousPeriod;
        }
        std::reverse (reverseFrames.begin(), reverseFrames.end());
        if (reverseFrames.size() < 4)
            return result;

        result.frames = std::move (reverseFrames);
        result.referencePeriodFrames = referencePeriod;

        // ── Sub-frame refinement ───────────────────────────────────────────────
        // The path lives on whole frames (20 ms at 50 fps). Reporting tempo as
        // 60*fps / median-integer-interval quantised it to 60*fps/k: 125.00 or
        // 130.43 BPM, never 128 - the most common tempo in the target genre - and
        // every beat time carried up to +-10 ms of grid error. Measured on the
        // first real-music run (FMAK, 2026-12-06): all 30 neural tempos sat
        // exactly on that lattice. The fixtures only ever used 120 BPM, which is
        // exactly 25 frames, so no test could see it.
        //
        // Each beat with real evidence moves to the parabolic vertex of its local
        // activation peak. Beats the path bridged through silence keep their frame.
        result.positions.reserve (result.frames.size());
        double selectedStrength = 0.0;
        for (const int f : result.frames)
        {
            selectedStrength += std::max (0.0, ((double) activation[(size_t) f] - median) / scale);
            double position = (double) f;
            int peak = f;
            if (f > 0 && activation[(size_t) (f - 1)] > activation[(size_t) peak]) peak = f - 1;
            if (f + 1 < frameCount && activation[(size_t) (f + 1)] > activation[(size_t) peak]) peak = f + 1;
            if (peak > 0 && peak + 1 < frameCount
                && ((double) activation[(size_t) peak] - median) > 0.5 * scale)
            {
                const double a = activation[(size_t) (peak - 1)];
                const double b = activation[(size_t) peak];
                const double c = activation[(size_t) (peak + 1)];
                const double curvature = a - 2.0 * b + c;
                const double offset = curvature < -1.0e-9 ? std::clamp (0.5 * (a - c) / curvature, -0.5, 0.5) : 0.0;
                position = (double) peak + offset;
            }
            result.positions.push_back (position);
        }

        // ── Tempo: median slope over long spans ────────────────────────────────
        // A span of k beats divides any residual position error by k, and the
        // median over all spans ignores a stray beat or a short wrong section.
        const size_t beats = result.positions.size();
        const size_t span = std::clamp<size_t> ((beats - 1) / 2, 1, 32);
        std::vector<double> slopes;
        slopes.reserve (beats - span);
        for (size_t i = 0; i + span < beats; ++i)
            slopes.push_back ((result.positions[i + span] - result.positions[i]) / (double) span);
        std::sort (slopes.begin(), slopes.end());
        const double medianPeriod = slopes[slopes.size() / 2];
        result.bpm = medianPeriod > 0.0 ? 60.0 * framesPerSecond / medianPeriod : 0.0;

        // Regularity must be measured against something the BACKTRACK DID NOT PRODUCE.
        //
        // This previously compared each interval to reversePeriods[i]. But the backtrack
        // builds frames by `frame -= period` using exactly those periods, so
        // frames[i] - frames[i-1] == reversePeriods[i] holds identically, by construction:
        // timingError was always 0.0 and regularity always exactly 1.0. Confidence then
        // collapsed to the evidence term alone — how strong the activations were at the
        // frames the path chose — which is self-fulfilling, because the path maximises that
        // very quantity. Measured effect: structureless random activations scored 0.67
        // against kNeuralBeatConfidenceFloor = 0.35, and a wrong-tempo irregular grid scored
        // HIGHER (0.98) than a correct but quiet one (0.77). The gate protecting the DSP
        // grid from a bad neural override was close to inoperative, and inverted.
        //
        // The median span period is an independent reference: it comes from the decoded frames
        // as a population, not from the per-state period that placed any individual beat. A
        // grid with gradual tempo drift still scores high (small per-interval deviations,
        // which the tempo-state path is designed to permit); a grid whose spacing wanders
        // does not.
        //
        // KNOWN TRADE-OFF: a single global median penalises a track with a LARGE deliberate
        // tempo change (say 128 -> 140 at a drop), because both halves deviate from the
        // one median. The accelerando case in StemDeckBeatGridDecoderTest still passes, so
        // ordinary drift is fine, but a local/windowed median would handle sectioned tempo
        // better. Not done here: choosing the window is a calibration decision, and per
        // CLAUDE.md §11 that is not judgeable on synthetic input — it needs the real-music
        // corpus (§10 item 4).
        double timingError = 0.0;
        for (size_t i = 1; i < beats; ++i)
        {
            const double actual = result.positions[i] - result.positions[i - 1];
            timingError += std::abs (actual - medianPeriod) / std::max (1.0, medianPeriod);
        }
        const double regularity = 1.0 / (1.0 + timingError / (double) (beats - 1));
        const double evidence = selectedStrength / (double) result.frames.size();
        // Map arbitrarily strong evidence asymptotically instead of hard-clamping
        // it to 1.0. A generated click can be extremely clear, but the decoder
        // should never claim mathematical certainty about musical time.
        result.confidence = std::clamp (
            (1.0 - std::exp (-evidence / 0.85)) * regularity,
            0.0, 0.999);
        return result;
    }
};
} // namespace stemdeck
