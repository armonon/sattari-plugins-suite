#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace sattari::dsp
{
// Causal harmonic/percussive soft mask (HPSS, after Fitzgerald 2010) for real-time use.
//
// Fed a stream of STFT magnitude frames, it estimates for each bin how TONAL (harmonic)
// vs how NOISY/percussive it is and returns a soft "tonalness" weight in [0,1]:
//   ~1  steady partial (a real note/harmonic)  -> safe to pitch-shift
//   ~0  broadband / transient (a hat, air, a click) -> leave it exactly where it is
//
// Harmonic energy is HORIZONTAL structure in the spectrogram (steady over TIME at one
// frequency): estimated by a median over the most recent magnitude frames at each bin.
// Percussive energy is VERTICAL structure (broadband within ONE frame): estimated by a
// median over a frequency window around each bin. The soft mask is the Wiener form
//     w = H^p / (H^p + P^p).
//
// The time median uses only PAST frames (causal), so it adds NO latency — at the cost of
// a one-sided estimate, which is the right trade for a live plugin. A light temporal EMA
// on the output weight suppresses frame-to-frame flicker (zipper) at routing thresholds.
// After prepare() there is no allocation and no locking: real-time safe.
class HarmonicMask
{
public:
    // numBins   : spectrum length fed to process() (e.g. FFT/2 + 1).
    // timeFrames: history depth for the harmonic (time) median; forced odd.
    // freqRadius: half-width of the percussive (frequency) median window.
    void prepare (int numBins, int timeFrames = 15, int freqRadius = 15)
    {
        bins  = std::max (1, numBins);
        nTime = std::max (1, timeFrames | 1);   // odd so the median is a real sample
        fRad  = std::max (1, freqRadius);
        ring.assign ((std::size_t) bins * (std::size_t) nTime, 0.0f);
        timeSorted.assign ((std::size_t) bins * (std::size_t) nTime, 0.0f);
        fwin.assign ((std::size_t) (2 * fRad + 1), 0.0f);
        smooth.assign ((std::size_t) bins, 0.5f);
        reset();
    }

    void reset()
    {
        std::fill (ring.begin(), ring.end(), 0.0f);
        std::fill (timeSorted.begin(), timeSorted.end(), 0.0f);
        std::fill (smooth.begin(), smooth.end(), 0.5f);
        writeIdx = 0;
        filled   = 0;
    }

    // Push the current magnitude frame (length numBins) and write the per-bin tonalness
    // weight into wOut (length numBins). p = mask sharpness (2 = power Wiener; higher =
    // harder split). ema = temporal smoothing of the weight in [0,1] (0 = none).
    void process (const float* mag, float* wOut, float p = 2.0f, float ema = 0.5f)
    {
        // Retain each bin's exact time-window order statistics. Only one sample
        // leaves and enters per frame, so updating the sorted window avoids a
        // separate copy and nth_element for every bin on every frame.
        float* row = &ring[(std::size_t) writeIdx * (std::size_t) bins];
        for (int k = 0; k < bins; ++k)
        {
            // Nonfinite FFT input must not break the sorted-window invariant
            // or poison its history. Finite magnitudes retain their exact bits.
            const float sample = std::isfinite (mag[k]) ? mag[k] : 0.0f;
            float* sorted = &timeSorted[(std::size_t) k * (std::size_t) nTime];
            if (filled == nTime)
                replaceSorted (sorted, filled, row[(std::size_t) k], sample);
            else
                insertSorted (sorted, filled, sample);
            row[(std::size_t) k] = sample;
        }
        writeIdx = (writeIdx + 1) % nTime;
        if (filled < nTime) ++filled;

        const float a = std::min (std::max (ema, 0.0f), 1.0f);

        // Adjacent frequency windows overlap completely except at their edges.
        // Sort the first one once, then replace/remove/insert just those edges.
        int freqCount = std::min (bins, fRad + 1);
        std::copy_n (row, freqCount, fwin.data());
        std::sort (fwin.begin(), fwin.begin() + freqCount);

        for (int k = 0; k < bins; ++k)
        {
            // Harmonic estimate: median over the last `filled` frames at bin k.
            const float H = timeSorted[(std::size_t) k * (std::size_t) nTime
                                       + (std::size_t) (filled / 2)];

            // Percussive estimate: median over the frequency window around bin k (current frame).
            const float P = fwin[(std::size_t) (freqCount / 2)];

            const float hp = std::pow (H, p), pp = std::pow (P, p);
            const float denom = hp + pp;
            const float w = denom > 1.0e-20f ? hp / denom : 0.5f;

            // Temporal EMA on the weight for stable routing.
            const float s = a * smooth[(std::size_t) k] + (1.0f - a) * w;
            smooth[(std::size_t) k] = s;
            wOut[k] = s;

            const int leaving = k - fRad;
            const int entering = k + fRad + 1;
            if (leaving >= 0 && entering < bins)
                replaceSorted (fwin.data(), freqCount, row[leaving], row[entering]);
            else if (leaving >= 0)
                removeSorted (fwin.data(), freqCount--, row[leaving]);
            else if (entering < bins)
                insertSorted (fwin.data(), freqCount++, row[entering]);
        }
    }

    int numBins() const { return bins; }

private:
    static void insertSorted (float* values, int count, float value)
    {
        int at = count;
        while (at > 0 && value < values[at - 1])
        {
            values[at] = values[at - 1];
            --at;
        }
        values[at] = value;
    }

    static void removeSorted (float* values, int count, float value)
    {
        const auto at = std::lower_bound (values, values + count, value);
        std::move (at + 1, values + count, at);
    }

    static void replaceSorted (float* values, int count, float previous, float value)
    {
        int at = (int) (std::lower_bound (values, values + count, previous) - values);
        if (value < previous)
        {
            while (at > 0 && value < values[at - 1])
            {
                values[at] = values[at - 1];
                --at;
            }
        }
        else
        {
            while (at + 1 < count && values[at + 1] < value)
            {
                values[at] = values[at + 1];
                ++at;
            }
        }
        values[at] = value;
    }

    int bins = 0, nTime = 1, fRad = 1, writeIdx = 0, filled = 0;
    std::vector<float> ring;               // nTime x bins, ring of recent magnitude frames
    std::vector<float> timeSorted;        // bins x nTime, exact sorted time windows
    std::vector<float> fwin, smooth;      // scratch + per-bin smoothed weight
};
} // namespace sattari::dsp
