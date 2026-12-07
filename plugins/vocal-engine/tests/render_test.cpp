// SPDX-License-Identifier: AGPL-3.0-or-later
// Offline render test for the Vocal Engine v0.1 prototype.
// Runs the real processor headless on synthetic vocal-like signals and checks:
// output safety, bit-exact determinism across block sizes, tuning, the Performance Map,
// state recall, reported latency and CPU cost.

#include "../src/PluginProcessor.h"
#include <juce_audio_utils/juce_audio_utils.h>
#include <chrono>
#include <cstdio>

using namespace ve;

namespace
{
constexpr double sr = 48000.0;
int failures = 0;

void check (bool ok, const juce::String& what)
{
    std::printf ("%s  %s\n", ok ? "PASS" : "FAIL", what.toRawUTF8());
    if (! ok) ++failures;
}

void setParam (VocalEngineProcessor& p, const char* id, float value)
{
    auto* param = p.apvts.getParameter (id);
    param->setValueNotifyingHost (param->convertTo0to1 (value));
}

float harmonicSample (double& phase, double hz)
{
    phase += hz / sr;
    phase -= std::floor (phase);
    const int harmonics = std::min (30, (int) (sr * 0.45 / hz));
    float s = 0.0f;
    for (int h = 1; h <= harmonics; ++h)
        s += (float) std::sin (juce::MathConstants<double>::twoPi * phase * h) / (float) h;
    return s * 0.5f;
}

// Repeating 4 s cycle: rapped syllables with "s" noise, a sustained sung note with vibrato, then silence.
std::vector<float> phrases (double seconds)
{
    juce::Random rng (42);
    std::vector<float> out ((size_t) (seconds * sr));
    double phase = 0.0, sylHz = 150.0;
    float prevNoise = 0.0f;
    int lastSyl = -1;
    for (size_t i = 0; i < out.size(); ++i)
    {
        const double t = std::fmod ((double) i / sr, 4.0);
        float s = 0.0f;
        if (t < 1.6)
        {
            const int syl = (int) (t / 0.18);
            if (syl != lastSyl) { lastSyl = syl; sylHz = 150.0 * std::exp2 ((rng.nextFloat() * 3.0 - 1.0) / 12.0); }
            const double local = t - syl * 0.18;
            if (local < 0.14)
            {
                const float env = (float) std::min (1.0, local / 0.01) * (float) std::min (1.0, (0.14 - local) / 0.04);
                s = harmonicSample (phase, sylHz) * 0.6f * env;
                if (syl % 4 == 3 && local < 0.06)
                {
                    const float noise = rng.nextFloat() * 2.0f - 1.0f;
                    s += (noise - prevNoise) * 0.08f;
                    prevNoise = noise;
                }
            }
        }
        else if (t < 3.4)
        {
            const double local = t - 1.6;
            const double cents = -35.0 + 20.0 * std::sin (juce::MathConstants<double>::twoPi * 5.5 * local);
            const float env = (float) std::min (1.0, local / 0.05) * (float) std::min (1.0, (1.8 - local) / 0.05);
            s = harmonicSample (phase, 220.0 * std::exp2 (cents / 1200.0)) * 0.5f * env;
        }
        out[i] = s;
    }
    return out;
}

std::vector<float> tone (double seconds, double hz, float amp)
{
    std::vector<float> out ((size_t) (seconds * sr));
    double phase = 0.0;
    for (auto& s : out) s = harmonicSample (phase, hz) * amp;
    return out;
}

std::vector<float> whisper (double seconds)
{
    juce::Random rng (9);
    std::vector<float> out ((size_t) (seconds * sr));
    for (auto& s : out) s = (rng.nextFloat() * 2.0f - 1.0f) * 0.043f;
    return out;
}

struct Render
{
    std::vector<float> left, right;
    float maxDotDeviation = 0.0f, finalDotX = 0.5f, finalDotY = 0.5f;
    double seconds = 0.0;
};

template <typename BlockSizeFn>
Render render (VocalEngineProcessor& p, const std::vector<float>& input, BlockSizeFn nextBlockSize)
{
    constexpr int maxBlock = 1024;
    p.prepareToPlay (sr, maxBlock);
    juce::AudioBuffer<float> buffer (2, maxBlock);
    juce::MidiBuffer midi;
    Render r;
    r.left.resize (input.size());
    r.right.resize (input.size());

    const auto start = std::chrono::steady_clock::now();
    size_t pos = 0;
    while (pos < input.size())
    {
        const int n = (int) std::min ((size_t) nextBlockSize(), input.size() - pos);
        buffer.setSize (2, n, false, false, true);
        for (int ch = 0; ch < 2; ++ch)
            std::copy (input.begin() + (long) pos, input.begin() + (long) pos + n, buffer.getWritePointer (ch));
        p.processBlock (buffer, midi);
        std::copy (buffer.getReadPointer (0), buffer.getReadPointer (0) + n, r.left.begin() + (long) pos);
        std::copy (buffer.getReadPointer (1), buffer.getReadPointer (1) + n, r.right.begin() + (long) pos);
        r.maxDotDeviation = std::max ({ r.maxDotDeviation, std::abs (p.dotX.load() - 0.5f), std::abs (p.dotY.load() - 0.5f) });
        pos += (size_t) n;
    }
    r.seconds = std::chrono::duration<double> (std::chrono::steady_clock::now() - start).count();
    r.finalDotX = p.dotX.load();
    r.finalDotY = p.dotY.load();
    return r;
}

Render render512 (VocalEngineProcessor& p, const std::vector<float>& input)
{
    return render (p, input, [] { return 512; });
}

// Median YIN estimate over [from, to).
double measurePitch (const std::vector<float>& l, const std::vector<float>& r, size_t from, size_t to)
{
    constexpr int window = 2048;
    const int minTau = (int) (sr / 500.0), maxTau = (int) (sr / 80.0);
    std::vector<double> estimates;
    std::vector<float> d ((size_t) maxTau + 1);
    for (size_t start = from; start + window + (size_t) maxTau < to; start += 1024)
    {
        float running = 0.0f;
        for (int tau = 1; tau <= maxTau; ++tau)
        {
            float sum = 0.0f;
            for (int j = 0; j < window; ++j)
            {
                const size_t a = start + (size_t) j, b = a + (size_t) tau;
                const float e = (l[a] + r[a]) - (l[b] + r[b]);
                sum += e * e;
            }
            running += sum;
            d[(size_t) tau] = running > 0.0f ? sum * (float) tau / running : 1.0f;
        }
        int best = -1;
        for (int tau = minTau; tau < maxTau; ++tau)
            if (d[(size_t) tau] < 0.15f)
            {
                while (tau + 1 < maxTau && d[(size_t) tau + 1] < d[(size_t) tau]) ++tau;
                best = tau;
                break;
            }
        if (best < 2) continue;
        const float s0 = d[(size_t) best - 1], s1 = d[(size_t) best], s2 = d[(size_t) best + 1];
        const float denom = s0 - 2.0f * s1 + s2;
        const double refined = best + (std::abs (denom) > 1.0e-9f ? 0.5 * (s0 - s2) / denom : 0.0);
        estimates.push_back (sr / refined);
    }
    if (estimates.empty()) return 0.0;
    std::sort (estimates.begin(), estimates.end());
    return estimates[estimates.size() / 2];
}

double cents (double hz, double reference) { return 1200.0 * std::log2 (hz / reference); }

bool allFinite (const Render& r)
{
    for (size_t i = 0; i < r.left.size(); ++i)
        if (! std::isfinite (r.left[i]) || ! std::isfinite (r.right[i])) return false;
    return true;
}

float peak (const Render& r)
{
    float m = 0.0f;
    for (size_t i = 0; i < r.left.size(); ++i) m = std::max ({ m, std::abs (r.left[i]), std::abs (r.right[i]) });
    return m;
}

float rmsDb (const Render& r)
{
    double sum = 0.0;
    for (size_t i = 0; i < r.left.size(); ++i) sum += 0.5 * ((double) r.left[i] * r.left[i] + (double) r.right[i] * r.right[i]);
    return gainToDb ((float) std::sqrt (sum / (double) r.left.size()));
}

float maxDifference (const Render& a, const Render& b)
{
    float m = 0.0f;
    for (size_t i = 0; i < a.left.size(); ++i)
        m = std::max ({ m, std::abs (a.left[i] - b.left[i]), std::abs (a.right[i] - b.right[i]) });
    return m;
}
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    // --snapshot <file.png>: render the editor offscreen and save it, then exit.
    if (argc == 3 && juce::String (argv[1]) == "--snapshot")
    {
        VocalEngineProcessor p;
        p.loadPreset (1);
        render512 (p, tone (2.0, 220.0, 0.6f));
        std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
        const auto image = editor->createComponentSnapshot (editor->getLocalBounds(), true, 2.0f);
        juce::File file (juce::File::getCurrentWorkingDirectory().getChildFile (argv[2]));
        file.deleteFile();
        juce::FileOutputStream out (file);
        juce::PNGImageFormat().writeImageToStream (image, out);
        std::printf ("Saved %s\n", file.getFullPathName().toRawUTF8());
        return 0;
    }
    const auto input = phrases (8.0);
    const double inputSeconds = (double) input.size() / sr;

    std::printf ("== Safety: every preset, both quality modes\n");
    const int numPresets = (int) factoryPresets().size();
    for (int preset = 0; preset < numPresets; ++preset)
        for (int quality = 0; quality < 2; ++quality)
        {
            VocalEngineProcessor p;
            p.loadPreset (preset);
            setParam (p, pid::quality, (float) quality);
            const auto r = render512 (p, input);
            const juce::String name = factoryPresets()[(size_t) preset].name + (quality == QualityMix ? " / Mix" : " / Tracking");
            check (allFinite (r) && peak (r) <= Limiter::ceiling + 1.0e-6f && rmsDb (r) > -40.0f,
                   name + juce::String::formatted (": peak %.2f dBFS, rms %.1f dBFS, CPU %.2f%% of one core",
                                                   gainToDb (peak (r)), rmsDb (r), 100.0 * r.seconds / inputSeconds));
        }

    {
        VocalEngineProcessor p;
        p.loadPreset (0);
        for (int k = 0; k < NumKnobs; ++k) setParam (p, knobIds[k], 1.0f);
        setParam (p, pid::inGain, 18.0f);
        const auto r = render512 (p, input);
        check (allFinite (r) && peak (r) <= Limiter::ceiling + 1.0e-6f,
               juce::String::formatted ("Every knob in the red zone, +18 dB input: peak %.2f dBFS", gainToDb (peak (r))));
    }

    std::printf ("== Determinism: identical output whatever the host block size\n");
    for (int quality = 0; quality < 2; ++quality)
    {
        VocalEngineProcessor a, b;
        a.loadPreset (1); b.loadPreset (1);
        setParam (a, pid::quality, (float) quality);
        setParam (b, pid::quality, (float) quality);
        const auto ra = render512 (a, input);
        juce::Random rng (7);
        const auto rb = render (b, input, [&rng] { return 1 + rng.nextInt (700); });
        const float diff = maxDifference (ra, rb);
        check (diff == 0.0f, juce::String (quality == QualityMix ? "Mix" : "Tracking")
                                 + juce::String::formatted (": blocks of 512 vs random 1-700 samples, max difference %g", diff));
    }

    std::printf ("== Lock: pitch correction on a note 40 cents flat of A3\n");
    {
        const auto flat = tone (4.0, 220.0 * std::exp2 (-40.0 / 1200.0), 0.4f);
        auto setup = [] (VocalEngineProcessor& p, float lock)
        {
            p.loadPreset (2);
            setParam (p, knobIds[Lock], lock);
            setParam (p, modeIds[Lock], (float) LockTight);
            setParam (p, pid::key, 9.0f);
            setParam (p, pid::scale, 0.0f);
            setParam (p, modeIds[Layers], (float) LayersOff);
            setParam (p, knobIds[Space], 0.0f);
            setParam (p, knobIds[Texture], 0.0f);
            setParam (p, pid::expression, 0.0f);
        };
        VocalEngineProcessor on, off;
        setup (on, 1.0f);
        setup (off, 0.0f);
        const auto ron = render512 (on, flat), roff = render512 (off, flat);
        const size_t from = (size_t) (2.0 * sr), to = flat.size();
        const double hzOn = measurePitch (ron.left, ron.right, from, to);
        const double hzOff = measurePitch (roff.left, roff.right, from, to);
        check (std::abs (cents (hzOn, 220.0)) < 8.0, juce::String::formatted ("Lock 100%%: output %.2f Hz, %+.1f cents from A3", hzOn, cents (hzOn, 220.0)));
        check (std::abs (cents (hzOff, 220.0) + 40.0) < 8.0, juce::String::formatted ("Lock 0%%: output %.2f Hz, %+.1f cents from A3 (input is -40)", hzOff, cents (hzOff, 220.0)));
    }

    std::printf ("== Performance Map\n");
    {
        VocalEngineProcessor p;
        p.loadPreset (1);
        setParam (p, pid::expression, 0.0f);
        const auto r = render512 (p, input);
        check (r.maxDotDeviation == 0.0f, juce::String::formatted ("Expression 0%%: dot never leaves home (max deviation %g)", r.maxDotDeviation));
    }
    {
        VocalEngineProcessor p;
        p.loadPreset (1);
        setParam (p, pid::expression, 1.0f);
        const auto r = render512 (p, whisper (4.0));
        check (r.finalDotY < 0.45f && r.finalDotX < 0.4f,
               juce::String::formatted ("Breathy whisper: dot at delivery %.2f, energy %.2f (expect rap side, low energy)", r.finalDotX, r.finalDotY));
    }
    {
        VocalEngineProcessor p;
        p.loadPreset (1);
        setParam (p, pid::expression, 1.0f);
        const auto r = render512 (p, tone (4.0, 220.0, 0.9f));
        check (r.finalDotX > 0.75f && r.finalDotY > 0.7f,
               juce::String::formatted ("Loud held note: dot at delivery %.2f, energy %.2f (expect sung side, high energy)", r.finalDotX, r.finalDotY));
    }
    {
        VocalEngineProcessor p;
        p.loadPreset (1);
        setParam (p, pid::expression, 1.0f);
        setParam (p, mapLockIds[Layers], 1.0f);
        render512 (p, tone (4.0, 220.0, 0.9f));
        const float eff = p.effectiveKnobs[Layers].load();
        const float set = factoryPresets()[1].knobs[Layers];
        check (std::abs (eff - set) < 1.0e-4f, juce::String::formatted ("Map lock: Layers stays at %.3f while the dot moves (effective %.3f)", set, eff));
    }

    std::printf ("== Latency and state\n");
    {
        VocalEngineProcessor p;
        p.prepareToPlay (sr, 512);
        const int tracking = p.getLatencyForQuality (QualityTracking), mix = p.getLatencyForQuality (QualityMix);
        check (tracking < (int) (sr * 0.003) && mix > tracking,
               juce::String::formatted ("Reported latency: Tracking %d samples (%.2f ms), Mix %d samples (%.2f ms)",
                                        tracking, tracking * 1000.0 / sr, mix, mix * 1000.0 / sr));

        setParam (p, knobIds[Impact], 0.123f);
        setParam (p, modeIds[Space], (float) SpaceHall);
        p.loadPreset (3);
        setParam (p, knobIds[Impact], 0.123f);
        juce::MemoryBlock state;
        p.getStateInformation (state);
        setParam (p, knobIds[Impact], 0.9f);
        p.loadPreset (0);
        p.setStateInformation (state.getData(), (int) state.getSize());
        const float restored = p.apvts.getRawParameterValue (knobIds[Impact])->load();
        check (std::abs (restored - 0.123f) < 1.0e-3f && p.currentPreset.load() == 3,
               juce::String::formatted ("State recall: Impact %.3f, preset %d", restored, p.currentPreset.load()));
    }

    std::printf ("\n%s: %d failure(s)\n", failures == 0 ? "ALL PASSED" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
