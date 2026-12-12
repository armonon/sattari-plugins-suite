// Tempo re-export through the APP's export path: ArrangementMixdownJob, the job
// the Export Center's "Export Final Mix" and "At Another Tempo..." buttons run.
// (stemdeck_tempo_reexport.cpp covers the separate SessionRenderer pipeline.)
//
// A take performed at 124 BPM is exported at 128. Checks:
//   1. Control: the plain export (no re-time) does NOT sit on a 128 grid.
//   2. Re-timed export: every beat lands on the 128 grid (<= 3 ms over 30 beats).
//   3. Pitch kept: the 1 kHz burst still measures ~1 kHz.
//   4. Timeline scales: a clip placed at 2.0 s starts at 2.0 * 124/128 s.
//   5. Automation scales: a gain cut written at 20 s lands at 20 * 124/128 s.
//   6. Clip trim honoured: only the trimmed source segment is stretched.
//   7. Deterministic: two re-timed exports are byte-identical.
//   8. The job's temporary stretched files are removed afterwards.
//   9. TempoTimeMap maths: identity, constant ratio, a step change.
//  10. A take whose tempo MOVED (124 for 10 s, then 126) exported at 128 with
//      the recorded tempo curve: every beat on one 128 grid, pitch kept. And the
//      control: a single 124 ratio does NOT get the second half onto the grid.
//
// Material: generated tone bursts. This proves timing, pitch and plumbing on
// clean transients. How Rubber Band sounds on real music still needs listening.
#include "ArrangementMixdownJob.h"
#include "TempoTimeMap.h"
#include <iostream>
#include <string>
#include <vector>
#include <cmath>

using namespace stemdeck::offline;

namespace
{
int fails = 0;
void check (bool ok, const std::string& what)
{
    std::cout << "  " << (ok ? "OK  " : "FAIL") << "  " << what << "\n";
    if (! ok) ++fails;
}

constexpr double SR = 48000.0;

juce::AudioBuffer<float> burstTrack (double bpm, double secs, double hz, double burstSec)
{
    const int n = (int) (SR * secs);
    juce::AudioBuffer<float> b (2, n);
    b.clear();
    for (double t = 0.0; t < secs; t += 60.0 / bpm)
    {
        const int s0 = (int) std::llround (t * SR), len = (int) (burstSec * SR);
        for (int i = 0; i < len && s0 + i < n; ++i)
        {
            const double fade = juce::jmin (1.0, juce::jmin (i, len - i) / (0.002 * SR));
            const float v = (float) (0.5 * fade * std::sin (2.0 * juce::MathConstants<double>::pi * hz * i / SR));
            b.setSample (0, s0 + i, v); b.setSample (1, s0 + i, v);
        }
    }
    return b;
}

bool writeWav (const juce::File& f, const juce::AudioBuffer<float>& b)
{
    f.deleteFile();
    std::unique_ptr<juce::OutputStream> stream = f.createOutputStream();
    if (stream == nullptr) return false;
    juce::WavAudioFormat wav;
    auto w = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}
                                              .withSampleRate (SR).withNumChannels (2).withBitsPerSample (24));
    return w != nullptr && w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples()) && w->flush();
}

juce::AudioBuffer<float> readWav (const juce::File& f)
{
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
    juce::AudioBuffer<float> b;
    if (r == nullptr) return b;
    b.setSize ((int) r->numChannels, (int) r->lengthInSamples);
    r->read (&b, 0, (int) r->lengthInSamples, 0, true, true);
    return b;
}

std::vector<double> onsets (const juce::AudioBuffer<float>& b, double threshold = 0.1, double holdSec = 0.2)
{
    std::vector<double> out;
    juce::int64 last = -(juce::int64) (holdSec * SR) - 1;
    for (int i = 0; i < b.getNumSamples(); ++i)
    {
        const bool loud = std::abs (b.getSample (0, i)) > threshold;
        if (loud && i - last > (juce::int64) (holdSec * SR)) out.push_back ((double) i / SR);
        if (loud) last = i;
    }
    return out;
}

double gridError (const std::vector<double>& on, double period, int count)
{
    if ((int) on.size() < count) return 1.0e9;
    double worst = 0.0;
    for (int k = 0; k < count; ++k)
        worst = juce::jmax (worst, std::abs (on[(size_t) k] - (on[0] + k * period)));
    return worst;
}

double zcFrequency (const juce::AudioBuffer<float>& b, double t0, double dur)
{
    const int s0 = (int) (t0 * SR), s1 = juce::jmin (b.getNumSamples(), (int) ((t0 + dur) * SR));
    int crossings = 0;
    for (int i = s0 + 1; i < s1; ++i)
        if ((b.getSample (0, i - 1) < 0.0f) != (b.getSample (0, i) < 0.0f)) ++crossings;
    return crossings / (2.0 * (s1 - s0) / SR);
}

int retimeDirsIn (const juce::File& tmp)
{
    return tmp.getNumberOfChildFiles (juce::File::findDirectories, "SongboardTempoExport*");
}

// Render the clip through the real job. targetBpm <= 0 means a plain export.
// Phase-continuous bursts for a tempo curve given as steps (time, bpm): a burst
// wherever the integrated beat phase crosses an integer. This is what a synced
// deck plays while the master tempo moves.
juce::AudioBuffer<float> burstTrackCurve (const std::vector<std::pair<double, double>>& steps,
                                          double secs, double hz, double burstSec)
{
    const int n = (int) (SR * secs);
    juce::AudioBuffer<float> b (2, n);
    b.clear();
    double phase = 0.0;
    size_t seg = 0;
    const int len = (int) (burstSec * SR);
    for (int i = 0; i < n; ++i)
    {
        const double t = i / SR;
        while (seg + 1 < steps.size() && t >= steps[seg + 1].first) ++seg;
        const double next = phase + steps[seg].second / 60.0 / SR;
        if (i == 0 || std::floor (next) > std::floor (phase))
            for (int k = 0; k < len && i + k < n; ++k)
            {
                const double fade = juce::jmin (1.0, juce::jmin (k, len - k) / (0.002 * SR));
                const float v = (float) (0.5 * fade * std::sin (2.0 * juce::MathConstants<double>::pi * hz * k / SR));
                b.setSample (0, i + k, v); b.setSample (1, i + k, v);
            }
        phase = next;
    }
    return b;
}

juce::AudioBuffer<float> exportClipCurve (const MixdownClip& clip, std::vector<std::pair<double, double>> curve,
                                          double targetBpm, const juce::File& out)
{
    MixdownMasterSettings master;
    master.limiterCeilingDb = 0.0f;
    std::array<float, MidiClipPlayer::numLanes> gains {}; gains.fill (1.0f);
    ArrangementMixdownJob job (out, SR, { clip }, {}, 124.0, gains, master, {});
    job.setTempoRetime (std::move (curve), targetBpm);
    job.runJob();
    return readWav (out);
}

juce::AudioBuffer<float> exportClip (const MixdownClip& clip, double targetBpm, const juce::File& out)
{
    MixdownMasterSettings master;
    master.limiterCeilingDb = 0.0f;
    std::array<float, MidiClipPlayer::numLanes> gains {}; gains.fill (1.0f);
    ArrangementMixdownJob job (out, SR, { clip }, {}, 124.0, gains, master, {});
    if (targetBpm > 0.0) job.setTempoRetime (124.0, targetBpm);
    job.runJob();
    return readWav (out);
}
} // namespace

int main()
{
    if (! available())
    {
        std::cout << "  FAIL  this build has no offline stretcher (SATTARI_STEMDECK_HAS_RUBBERBAND=0)\n";
        return 1;
    }

    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getNonexistentChildFile ("StemDeckTempoExportJob", {}, false);
    dir.createDirectory();
    const auto source = dir.getChildFile ("take124.wav");
    // 40 s of 124-BPM bursts. The clip trims to HALF-WAY between beats 10 and 11,
    // so its first burst comes half a beat after the clip start. Ignoring the
    // trim would put a burst right at the clip start instead.
    if (! writeWav (source, burstTrack (124.0, 40.0, 1000.0, 0.06)))
    {
        std::cout << "  FAIL  could not write the source WAV\n";
        return 1;
    }

    const double r = 124.0 / 128.0;
    const double grid128 = 60.0 / 128.0;
    constexpr int kBeats = 30;

    MixdownClip clip;
    clip.file = source;
    clip.timelineStart = 2.0;
    clip.sourceStart = 60.0 / 124.0 * 10.5;      // trim to half-way through beat 10
    clip.length = 30.0;
    clip.gain = 1.0f;
    clip.gainAutomation = { { 0.0, 1.0f }, { 20.0, 1.0f }, { 20.001, 0.0f } };   // cut at 20 s (absolute)

    const auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory);
    const int dirsBefore = retimeDirsIn (tmp);

    // 1. Control.
    {
        const auto out = exportClip (clip, 0.0, dir.getChildFile ("native.wav"));
        const auto on = onsets (out);
        const double err = gridError (on, grid128, kBeats);
        std::cout << "  info  plain export: " << on.size() << " onsets, 128-grid error " << err * 1000.0 << " ms\n";
        check (err > 0.1, "control: the plain export does NOT follow a 128 grid (so check 2 means something)");
    }

    // 2-6.
    juce::MemoryBlock firstBytes;
    {
        const auto file = dir.getChildFile ("at128.wav");
        const auto out = exportClip (clip, 128.0, file);
        file.loadFileAsData (firstBytes);
        const auto on = onsets (out);
        const double err = gridError (on, grid128, kBeats);
        std::cout << "  info  re-timed export: " << on.size() << " onsets, first at "
                  << (on.empty() ? -1.0 : on[0]) << " s, 128-grid error " << err * 1000.0 << " ms\n";
        check (! out.hasBeenCleared() && out.getNumSamples() > 0, "re-timed export wrote audio");
        check (err <= 0.003, "re-timed export: every beat lands on the 128 grid (<= 3 ms over 30 beats)");

        const double expectedStart = 2.0 * r + 0.5 * (60.0 / 124.0) * r;   // clip start + half a beat
        check (! on.empty() && std::abs (on[0] - expectedStart) < 0.015,
               "timeline + trim scale: first burst at (2.0 s + half a 124 beat) * 124/128 (+/- 15 ms)");

        const double hz = on.size() > 4 ? zcFrequency (out, on[4] + 0.015, 0.03) : 0.0;
        std::cout << "  info  re-timed burst measures " << hz << " Hz\n";
        check (std::abs (hz - 1000.0) < 30.0, "pitch kept: the 1 kHz burst still measures ~1 kHz");

        const double cut = 20.0 * r;
        const double lastOnset = on.empty() ? 0.0 : on.back();
        std::cout << "  info  last onset " << lastOnset << " s, cut expected at " << cut << " s\n";
        check (lastOnset < cut + 0.01 && lastOnset > cut - grid128 - 0.01,
               "automation scales: the gain cut at 20 s lands at 20 * 124/128 s");

        check (! on.empty() && on[0] > 2.0 * r + 0.1,
               "trim honoured: no burst at the clip start (the untrimmed source would have one)");
    }

    // 7. Determinism.
    {
        const auto file = dir.getChildFile ("at128-again.wav");
        exportClip (clip, 128.0, file);
        juce::MemoryBlock again;
        file.loadFileAsData (again);
        check (again.getSize() > 44 && again == firstBytes, "deterministic: two re-timed exports are byte-identical");
    }

    // 9. TempoTimeMap maths.
    {
        const TempoTimeMap id;
        const TempoTimeMap flat ({ { 0.0, 124.0 } }, 128.0);
        const TempoTimeMap step ({ { 0.0, 124.0 }, { 10.0, 126.0 }, { 10.0, 126.0 } }, 128.0);
        check (id.isIdentity() && id.map (3.0) == 3.0, "time map: empty curve is the identity");
        check (std::abs (flat.map (20.0) - 20.0 * 124.0 / 128.0) < 1.0e-12, "time map: constant tempo scales by 124/128");
        check (std::abs (step.map (15.0) - (10.0 * 124.0 / 128.0 + 5.0 * 126.0 / 128.0)) < 1.0e-12
                   && step.breakpointsIn (0.0, 30.0).size() == 1,
               "time map: a step change integrates piecewise; repeated values add no breakpoint");
    }

    // 10. A take whose tempo moved.
    {
        const std::vector<std::pair<double, double>> curve { { 0.0, 124.0 }, { 10.0, 126.0 } };
        const auto moved = dir.getChildFile ("take124-126.wav");
        writeWav (moved, burstTrackCurve (curve, 30.0, 1000.0, 0.06));
        MixdownClip c;
        c.file = moved; c.timelineStart = 0.0; c.sourceStart = 0.0; c.length = 30.0; c.gain = 1.0f;

        constexpr int kAll = 55;   // ~30 s * 125 BPM: spans both tempos
        const auto withCurve = exportClipCurve (c, curve, 128.0, dir.getChildFile ("moved-curve.wav"));
        const auto onCurve = onsets (withCurve);
        const double errCurve = gridError (onCurve, grid128, kAll);
        std::cout << "  info  moved take, curve: " << onCurve.size() << " onsets, 128-grid error "
                  << errCurve * 1000.0 << " ms over " << kAll << " beats\n";
        check (errCurve <= 0.003, "tempo moved 124 -> 126: with the recorded curve every beat lands on one 128 grid");

        const double hz = onCurve.size() > 40 ? zcFrequency (withCurve, onCurve[40] + 0.015, 0.03) : 0.0;
        check (std::abs (hz - 1000.0) < 30.0, "tempo moved: pitch kept after the tempo change (~1 kHz)");

        const auto single = exportClipCurve (c, { { 0.0, 124.0 } }, 128.0, dir.getChildFile ("moved-single.wav"));
        const double errSingle = gridError (onsets (single), grid128, kAll);
        std::cout << "  info  moved take, single 124 ratio: 128-grid error " << errSingle * 1000.0 << " ms\n";
        check (errSingle > 0.05, "control: one 124 ratio does NOT put the 126 section on the 128 grid");
    }

    // 8. Cleanup.
    check (retimeDirsIn (tmp) == dirsBefore, "the job removes its temporary stretched clips");

    dir.deleteRecursively();
    std::cout << (fails == 0 ? "TEMPO_EXPORT_JOB_OK\n" : "TEMPO_EXPORT_JOB_FAILED\n");
    return fails == 0 ? 0 : 1;
}
