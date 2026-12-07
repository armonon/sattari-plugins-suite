// SPDX-License-Identifier: AGPL-3.0-or-later
// Offline render test for Vocal Engine.
// Runs the real processor headless on synthetic vocal-like signals and checks:
// output safety, bit-exact determinism across block sizes, tuning, the Performance Map,
// state recall and reported latency (CPU timing lives in --bench); and for the rack (v0.2): v0.1 session
// null, latency under reorder and bypass, undo/scene/A-B recall, malformed-state
// rejection, zero C++ allocations on the audio thread and click-free edits.
//
//   --snapshot <png> [scale]  render the editor (scale 1 or 2) and exit
//   --dump <dir>              write reference renders (raw float32) and exit
//   --null <dir>              compare against reference renders written by another build
//   --bench [n]               per-callback CPU (p50/p99/max) and memory (configuration n only), then exit

#include "../src/PluginProcessor.h"
#include <juce_audio_utils/juce_audio_utils.h>
#include <atomic>
#include <functional>
#include <tuple>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <mach/mach.h>

// ---- Allocation probe: counts C++ allocations while armed (audio-thread checks). ----
namespace allocationProbe { std::atomic<bool> armed { false }; std::atomic<int> count { 0 }; }
void* operator new (std::size_t size)
{
    if (allocationProbe::armed.load (std::memory_order_relaxed)) allocationProbe::count.fetch_add (1);
    if (void* p = std::malloc (size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t size) { return operator new (size); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept { std::free (p); }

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
Render renderAt (VocalEngineProcessor& p, const std::vector<float>& input, double rate, BlockSizeFn nextBlockSize)
{
    constexpr int maxBlock = 1024;
    p.prepareToPlay (rate, maxBlock);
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

template <typename BlockSizeFn>
Render render (VocalEngineProcessor& p, const std::vector<float>& input, BlockSizeFn nextBlockSize)
{
    return renderAt (p, input, sr, nextBlockSize);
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

// ---- Rack-era helpers -----------------------------------------------------------

// The fixed set of scenarios compared between builds ("old session null").
struct NullCase { juce::String name; int preset; int quality; double rate; int block; };
std::vector<NullCase> nullCases()
{
    std::vector<NullCase> cases;
    for (int preset = 0; preset < (int) factoryPresets().size(); ++preset)
        cases.push_back ({ "preset" + juce::String (preset) + "_mix_48000_512", preset, QualityMix, 48000.0, 512 });
    for (auto [rate, block] : { std::pair<double, int> { 44100.0, 64 }, { 48000.0, 32 }, { 96000.0, 1024 }, { 96000.0, 17 } })
        for (int quality = 0; quality < 2; ++quality)
            cases.push_back ({ "preset1_" + juce::String (quality == QualityMix ? "mix_" : "tracking_") + juce::String ((int) rate) + "_" + juce::String (block),
                               1, quality, rate, block });
    return cases;
}

std::vector<float> phrasesAt (double seconds, double rate)
{
    // Same phrase material resampled by index for other rates (deterministic, rate-independent content).
    const auto base = phrases (seconds);
    std::vector<float> out ((size_t) (seconds * rate));
    for (size_t i = 0; i < out.size(); ++i)
    {
        const double x = (double) i * sr / rate;
        const size_t j = std::min (base.size() - 2, (size_t) x);
        const float f = (float) (x - (double) j);
        out[i] = base[j] + f * (base[j + 1] - base[j]);
    }
    return out;
}

Render renderCase (VocalEngineProcessor& p, const NullCase& c)
{
    p.loadPreset (c.preset);
    setParam (p, pid::quality, (float) c.quality);
    return renderAt (p, phrasesAt (4.0, c.rate), c.rate, [&c] { return c.block; });
}

void writeRender (const juce::File& file, const Render& r)
{
    juce::MemoryBlock block;
    block.append (r.left.data(), r.left.size() * sizeof (float));
    block.append (r.right.data(), r.right.size() * sizeof (float));
    file.replaceWithData (block.getData(), block.getSize());
}

bool readRender (const juce::File& file, Render& r)
{
    juce::MemoryBlock block;
    if (! file.loadFileAsData (block) || block.getSize() % (2 * sizeof (float)) != 0) return false;
    const size_t n = block.getSize() / (2 * sizeof (float));
    r.left.assign (static_cast<const float*> (block.getData()), static_cast<const float*> (block.getData()) + n);
    r.right.assign (static_cast<const float*> (block.getData()) + n, static_cast<const float*> (block.getData()) + 2 * n);
    return true;
}

// Null depth: residual RMS relative to the reference RMS, in dB.
double nullDepthDb (const Render& reference, const Render& candidate)
{
    double diff = 0.0, ref = 0.0;
    const size_t n = std::min (reference.left.size(), candidate.left.size());
    for (size_t i = 0; i < n; ++i)
    {
        const double dl = (double) candidate.left[i] - reference.left[i], dr = (double) candidate.right[i] - reference.right[i];
        diff += dl * dl + dr * dr;
        ref += (double) reference.left[i] * reference.left[i] + (double) reference.right[i] * reference.right[i];
    }
    if (diff == 0.0) return -400.0;
    return 10.0 * std::log10 (diff / juce::jmax (ref, 1.0e-30));
}

// Click metric: the largest second difference near an edit, against the steady signal
// before and after it. A step or a broken waveform shows up as a spike.
struct ClickReport
{
    float edit = 0.0f, steady = 0.0f, whenMs = 0.0f;
    bool ok() const { return edit <= 2.0f * steady + 1.0e-4f; }
};
ClickReport clickAround (const Render& r, size_t at)
{
    auto d2 = [&r] (size_t from, size_t to, size_t* where = nullptr)
    {
        float m = 0.0f;
        for (size_t i = std::max<size_t> (from, 2); i < std::min (to, r.left.size()); ++i)
            for (const auto* x : { &r.left, &r.right })
            {
                const float v = std::abs ((*x)[i] - 2.0f * (*x)[i - 1] + (*x)[i - 2]);
                if (v > m) { m = v; if (where != nullptr) *where = i; }
            }
        return m;
    };
    const auto ms = [] (double v) { return (size_t) (v * sr / 1000.0); };
    ClickReport c;
    size_t where = at;
    c.edit = d2 (at - ms (1), at + ms (60), &where);   // swap fade, duck and refill all end well inside 60 ms
    c.whenMs = (float) (((double) where - (double) at) * 1000.0 / sr);
    c.steady = std::max (d2 (at - ms (120), at - ms (20)), d2 (at + ms (60), at + ms (160)));
    return c;
}

std::uint64_t footprintBytes()
{
    task_vm_info_data_t info {};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info (mach_task_self(), TASK_VM_INFO, (task_info_t) &info, &count) != KERN_SUCCESS) return 0;
    return info.phys_footprint;
}
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    // --snapshot <file.png> [scale]: render the editor offscreen (scale 1 or 2, default 2)
    // with a shared module in slot 7 and two macros assigned, save it, then exit.
    if ((argc == 3 || argc == 4) && juce::String (argv[1]) == "--snapshot")
    {
        const float scale = argc == 4 ? juce::jlimit (1.0f, 3.0f, (float) std::atof (argv[3])) : 2.0f;
        VocalEngineProcessor p;
        p.loadPreset (1);
        p.selectModule (6, ve::rack::deess);
        p.setMappingTarget (0, 0, 6 * ve::rack::macroControls + 1);
        p.setMappingTarget (1, 0, 6 * ve::rack::macroControls + 2);
        setParam (p, ve::rack::macroId (0).toRawUTF8(), 0.4f);
        render512 (p, tone (2.0, 220.0, 0.6f));
        std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
        const auto image = editor->createComponentSnapshot (editor->getLocalBounds(), true, scale);
        juce::File file (juce::File::getCurrentWorkingDirectory().getChildFile (argv[2]));
        file.deleteFile();
        juce::FileOutputStream out (file);
        juce::PNGImageFormat().writeImageToStream (image, out);
        std::printf ("Saved %s\n", file.getFullPathName().toRawUTF8());
        return 0;
    }
    if (argc == 3 && juce::String (argv[1]) == "--dump")
    {
        juce::File dir (juce::File::getCurrentWorkingDirectory().getChildFile (argv[2]));
        dir.createDirectory();
        for (const auto& c : nullCases())
        {
            VocalEngineProcessor p;
            writeRender (dir.getChildFile (c.name + ".f32"), renderCase (p, c));
        }
        // A v0.1-style session blob from this build (state as the host stores it).
        VocalEngineProcessor p;
        p.loadPreset (4);
        setParam (p, knobIds[Impact], 0.71f);
        setParam (p, modeIds[Texture], (float) TextureGrit);
        setParam (p, pid::key, 2.0f);
        setParam (p, pid::scale, 1.0f);
        juce::MemoryBlock state;
        p.getStateInformation (state);
        dir.getChildFile ("session.bin").replaceWithData (state.getData(), state.getSize());
        writeRender (dir.getChildFile ("session.f32"), renderAt (p, phrasesAt (4.0, 48000.0), 48000.0, [] { return 256; }));
        std::printf ("Wrote %d reference renders to %s\n", (int) nullCases().size() + 1, dir.getFullPathName().toRawUTF8());
        return 0;
    }

#if VE_REFERENCE_DUMP_ONLY
    // Built against v0.1 only to write the reference renders for the session null.
    std::printf ("usage: --dump <dir>\n");
    return 2;
#else
    if (argc >= 2 && juce::String (argv[1]) == "--bench")
    {
        // `--bench <n>` runs only configuration n, so its memory reading starts from a fresh process.
        const std::tuple<double, int, int> configs[] { { 48000.0, 64, 1 }, { 96000.0, 64, 1 }, { 48000.0, 64, 8 }, { 96000.0, 64, 8 } };
        for (int c = 0; c < 4; ++c)
        {
            if (argc == 3 && juce::String (argv[2]).getIntValue() != c) continue;
            const auto [rate, block, instances] = configs[c];
            const auto before = footprintBytes();
            std::vector<std::unique_ptr<VocalEngineProcessor>> procs;
            for (int i = 0; i < instances; ++i) { procs.push_back (std::make_unique<VocalEngineProcessor>()); procs.back()->loadPreset (0); }
            const auto constructed = footprintBytes();
            for (auto& proc : procs) proc->prepareToPlay (rate, block);
            const auto after = footprintBytes();
            const auto input = phrasesAt (20.0, rate);
            juce::AudioBuffer<float> buffer (2, block);
            juce::MidiBuffer midi;
            // Every instance runs in the same callback, as a host would on one thread.
            sattari::rack::CallbackCpuMeter meter;
            for (size_t pos = 0; pos + (size_t) block <= input.size(); pos += (size_t) block)
            {
                const auto t0 = juce::Time::getHighResolutionTicks();
                for (auto& proc : procs)
                {
                    for (int ch = 0; ch < 2; ++ch) std::copy (input.begin() + (long) pos, input.begin() + (long) pos + block, buffer.getWritePointer (ch));
                    proc->processBlock (buffer, midi);
                }
                meter.record (juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0) / ((double) block / rate));
            }
            std::printf ("BENCH %d instance(s) %d Hz / %d: callback CPU p50 %.2f%% p99 %.2f%% max %.2f%% (%llu callbacks); memory +%.1f MB (constructed %.1f + prepared %.1f), prepared units %d, installed %d per instance\n",
                         instances, (int) rate, block, 100.0 * meter.percentile (0.5), 100.0 * meter.percentile (0.99), 100.0 * meter.max(),
                         (unsigned long long) meter.callbacks(), (double) (after - before) / (1024.0 * 1024.0), (double) (constructed - before) / (1024.0 * 1024.0),
                         (double) (after - constructed) / (1024.0 * 1024.0), procs.front()->preparedUnitCount(), procs.front()->installedUnitCount());
        }
        return 0;
    }

    const auto input = phrases (8.0);
    (void) input;

    juce::File referenceDir;
    if (argc == 3 && juce::String (argv[1]) == "--null")
        referenceDir = juce::File::getCurrentWorkingDirectory().getChildFile (argv[2]);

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
                   name + juce::String::formatted (": peak %.2f dBFS, rms %.1f dBFS", gainToDb (peak (r)), rmsDb (r)));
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


#endif // VE_REFERENCE_DUMP_ONLY
#if ! VE_REFERENCE_DUMP_ONLY
    std::printf ("== Rack: default chain, latency under reorder and bypass\n");
    {
        VocalEngineProcessor p;
        p.prepareToPlay (sr, 512);
        bool chain = true;
        for (int s = 0; s < 6; ++s) chain = chain && p.slotType (s) == ve::rack::defaultChain[(size_t) s];
        chain = chain && p.slotType (6) == ve::rack::empty && p.slotType (7) == ve::rack::empty;
        check (chain, "Default rack: Lock, Presence, Impact, Texture, Layers, Space, then two empty slots");

        juce::AudioBuffer<float> block (2, 512); juce::MidiBuffer midi;
        auto run = [&] (int blocks) { for (int i = 0; i < blocks; ++i) { block.clear(); p.processBlock (block, midi); } };
        run (2);
        const int base = p.getLatencyForQuality (QualityTracking);
        p.moveModule (0, 1); p.moveModule (1, 1); p.moveModule (2, 1); p.moveModule (3, 1); p.moveModule (4, 1);   // Lock to slot 6
        run (2);
        const int moved = p.getLatencyForQuality (QualityTracking);
        for (int s = 0; s < 6; ++s) p.setSlotBypass (s, true);
        run (2);
        const int bypassed = p.getLatencyForQuality (QualityTracking);
        check (base == moved && moved == bypassed && base > 0,
               juce::String::formatted ("Latency %d samples with the default chain, %d with Lock moved to slot 6, %d with every slot bypassed", base, moved, bypassed));
    }
    {
        // Alignment: an impulse through every rack configuration must come out exactly at the
        // reported latency (all slots bypassed, so the wet paths are silent and only alignment shows).
        auto impulseLag = [] (const std::function<void (VocalEngineProcessor&)>& setup, int& reported)
        {
            VocalEngineProcessor p;
            setParam (p, pid::quality, (float) QualityTracking);
            setup (p);
            p.prepareToPlay (sr, 256);
            for (int s = 0; s < ve::rack::slots; ++s) p.setSlotBypass (s, true);
            juce::AudioBuffer<float> block (2, 256); juce::MidiBuffer midi;
            for (int i = 0; i < 20; ++i) { block.clear(); p.processBlock (block, midi); }   // settle crossfades
            reported = p.getLatencySamples();
            int lag = -1; float best = 0.0f;
            for (int b = 0; b < 40; ++b)
            {
                block.clear();
                if (b == 0) { block.setSample (0, 0, 0.5f); block.setSample (1, 0, 0.5f); }
                p.processBlock (block, midi);
                for (int i = 0; i < 256; ++i)
                    if (std::abs (block.getSample (0, i)) > best) { best = std::abs (block.getSample (0, i)); lag = b * 256 + i; }
            }
            return lag;
        };
        int r1 = 0, r2 = 0, r3 = 0;
        const int l1 = impulseLag ([] (VocalEngineProcessor&) {}, r1);
        const int l2 = impulseLag ([] (VocalEngineProcessor& p) { p.moveModule (0, 1); p.moveModule (1, 1); p.moveModule (3, 1); }, r2);
        const int l3 = impulseLag ([] (VocalEngineProcessor& p) { p.selectModule (6, ve::rack::heat); p.selectModule (7, ve::rack::face); }, r3);
        check (l1 == r1 && l2 == r2 && l3 == r3,
               juce::String::formatted ("Bypassed impulse lands at the reported latency: default %d/%d, reordered %d/%d, with Heat and Face added %d/%d",
                                        l1, r1, l2, r2, l3, r3));
    }

    std::printf ("== v0.1 session null\n");
    if (referenceDir.isDirectory())
    {
        // The default chain is the v0.1 chain on the rack: it must be bit-identical (no
        // difference at all, reported as -400 dB).
        constexpr double thresholdDb = -400.0;
        double worst = -400.0;
        juce::String worstName;
        int compared = 0;
        for (const auto& c : nullCases())
        {
            Render reference;
            if (! readRender (referenceDir.getChildFile (c.name + ".f32"), reference)) continue;
            VocalEngineProcessor p;
            const double depth = nullDepthDb (reference, renderCase (p, c));
            ++compared;
            std::printf ("     %-34s null %8.1f dB\n", c.name.toRawUTF8(), depth);
            if (depth > worst) { worst = depth; worstName = c.name; }
        }
        check (compared == (int) nullCases().size() && worst <= thresholdDb,
               juce::String::formatted ("%d v0.1 renders (3 rates, blocks 17-1024, both modes) bit-identical: worst null %.1f dB %s",
                                        compared, worst, worstName.toRawUTF8()));
        juce::MemoryBlock session;
        Render reference;
        if (referenceDir.getChildFile ("session.bin").loadFileAsData (session) && readRender (referenceDir.getChildFile ("session.f32"), reference))
        {
            VocalEngineProcessor p;
            const auto loaded = p.restoreState (session.getData(), (int) session.getSize());
            bool chain = true;
            for (int s = 0; s < 6; ++s) chain = chain && p.slotType (s) == ve::rack::defaultChain[(size_t) s];
            const double depth = nullDepthDb (reference, renderAt (p, phrasesAt (4.0, 48000.0), 48000.0, [] { return 256; }));
            check (loaded.wasOk() && chain && depth <= thresholdDb,
                   juce::String::formatted ("v0.1 session blob loads into the default chain, bit-identical (null %.1f dB, %s)", depth,
                                            loaded.wasOk() ? "loaded" : loaded.getErrorMessage().toRawUTF8()));
        }
        else check (false, "v0.1 session fixture present in the reference folder");
    }
    else std::printf ("     (run with --null <dir> to compare against renders from v0.1)\n");

    std::printf ("== Undo, scenes and A/B\n");
    {
        VocalEngineProcessor p;
        p.prepareToPlay (sr, 512);
        setParam (p, knobIds[Impact], 0.2f);
        p.captureUndo();
        setParam (p, knobIds[Impact], 0.8f);
        p.selectModule (6, ve::rack::eq);
        p.undo();
        const bool undone = p.slotType (6) == ve::rack::empty && std::abs (p.value (knobIds[Impact]) - 0.8f) < 1.0e-4f;
        p.undo();
        const bool undone2 = std::abs (p.value (knobIds[Impact]) - 0.2f) < 1.0e-4f;
        p.redo(); p.redo();
        const bool redone = p.slotType (6) == ve::rack::eq;
        check (undone && undone2 && redone, "Undo walks back a module swap and a knob move; redo replays both");

        p.selectScene (1);
        setParam (p, knobIds[Space], 0.05f);
        p.selectModule (7, ve::rack::comp);
        p.selectScene (0);
        const bool scene1 = p.slotType (7) == ve::rack::empty && std::abs (p.value (knobIds[Space]) - 0.05f) > 0.01f;
        p.selectScene (1);
        const bool scene2 = p.slotType (7) == ve::rack::comp && std::abs (p.value (knobIds[Space]) - 0.05f) < 1.0e-4f;
        p.selectAB (1);
        setParam (p, pid::outGain, -6.0f);
        p.selectAB (0);
        const bool a = std::abs (p.value (pid::outGain)) < 1.0e-4f;
        p.selectAB (1);
        const bool b = std::abs (p.value (pid::outGain) + 6.0f) < 1.0e-4f;
        check (scene1 && scene2 && a && b, "Scenes 1-3 and A/B keep their own rack and knob settings");

        juce::MemoryBlock state;
        p.getStateInformation (state);
        VocalEngineProcessor q;
        const auto r = q.restoreState (state.getData(), (int) state.getSize());
        bool sameRack = true;
        for (int s = 0; s < ve::rack::slots; ++s) sameRack = sameRack && q.slotType (s) == p.slotType (s) && q.slotBypassed (s) == p.slotBypassed (s);
        const bool live = r.wasOk() && q.selectedScene() == 1 && q.selectedAB() == 1 && sameRack
                          && std::abs (q.value (pid::outGain) + 6.0f) < 1.0e-4f;
        q.selectScene (0);   // scene 1 as stored: EQ in slot 7, Space not at 0.05, slot 8 empty
        const bool storedScene = q.slotType (6) == ve::rack::eq && q.slotType (7) == ve::rack::empty
                                 && std::abs (q.value (knobIds[Space]) - 0.05f) > 0.01f;
        check (live && storedScene, "Host state recall keeps the live rack, the selected scene and side, and the stored scenes");
    }

    std::printf ("== Malformed state\n");
    {
        VocalEngineProcessor p;
        p.selectModule (6, ve::rack::deess);
        juce::MemoryBlock good, before, after;
        p.getStateInformation (good);
        p.getStateInformation (before);
        int rejected = 0, total = 0;
        auto attempt = [&] (const void* data, int size)
        {
            ++total;
            if (p.restoreState (data, size).failed()) ++rejected;
        };
        juce::Random rng (11);
        for (int i = 0; i < 2000; ++i)
        {
            juce::MemoryBlock noise ((size_t) rng.nextInt (4096) + 1);
            rng.fillBitsRandomly (noise.getData(), noise.getSize());
            attempt (noise.getData(), (int) noise.getSize());
        }
        for (int cut = 1; cut < (int) good.getSize(); cut += juce::jmax (1, (int) good.getSize() / 300))
            attempt (good.getData(), cut);
        for (int i = 0; i < 500; ++i)
        {
            auto bent = good;
            static_cast<unsigned char*> (bent.getData())[(size_t) rng.nextInt ((int) bent.getSize())] ^= (unsigned char) (1 + rng.nextInt (255));
            if (p.restoreState (bent.getData(), (int) bent.getSize()).wasOk()) p.restoreState (before.getData(), (int) before.getSize());
        }
        auto edited = [&] (const std::function<void (juce::ValueTree&)>& edit)
        {
            auto tree = juce::ValueTree::readFromData (good.getData(), good.getSize());
            edit (tree);
            juce::MemoryOutputStream out; tree.writeToStream (out);
            attempt (out.getData(), (int) out.getDataSize());
        };
        edited ([] (juce::ValueTree& t) { t.setProperty ("version", 99, nullptr); });
        edited ([] (juce::ValueTree& t) { t.getChild (0).getChild (0).setProperty ("value", 1.0e9, nullptr); });
        edited ([] (juce::ValueTree& t) { t.getChild (0).getChild (0).setProperty ("id", "no_such_parameter", nullptr); });
        edited ([] (juce::ValueTree& t) { t.removeChild (1, nullptr); });
        edited ([] (juce::ValueTree& t) { t.setProperty ("scene", 7, nullptr); });
        p.getStateInformation (after);
        check (rejected == total && after == before,
               juce::String::formatted ("%d/%d malformed states rejected (random bytes, truncations, bad version/range/id/section), state unchanged", rejected, total));
        const bool roundTrip = p.restoreState (good.getData(), (int) good.getSize()).wasOk() && p.slotType (6) == ve::rack::deess;
        check (roundTrip, "A valid state still loads after the malformed ones");
    }

    std::printf ("== Audio thread\n");
    {
        VocalEngineProcessor p;
        p.loadPreset (1);
        p.selectModule (6, ve::rack::comp);
        p.selectModule (7, ve::rack::eq);
        p.prepareToPlay (sr, 256);
        juce::AudioBuffer<float> block (2, 256); juce::MidiBuffer midi;
        juce::Random rng (3);
        auto feed = [&] (int b) { for (int ch = 0; ch < 2; ++ch) for (int i = 0; i < 256; ++i) block.setSample (ch, i, 0.3f * std::sin ((float) (b * 256 + i) * 0.05f)); };
        for (int b = 0; b < 40; ++b) { feed (b); p.processBlock (block, midi); }
        allocationProbe::count = 0;
        for (int b = 0; b < 400; ++b)
        {
            for (int k = 0; k < NumKnobs; ++k) setParam (p, knobIds[k], rng.nextFloat());
            setParam (p, ve::rack::controlId (6, 0).toRawUTF8(), rng.nextFloat());
            setParam (p, ve::rack::macroId (0).toRawUTF8(), rng.nextFloat());
            if (b % 50 == 0) setParam (p, ve::rack::slotId (2, "bypass").toRawUTF8(), (float) ((b / 50) % 2));
            feed (b);
            allocationProbe::armed = true;
            p.processBlock (block, midi);
            allocationProbe::armed = false;
        }
        check (allocationProbe::count.load() == 0,
               juce::String::formatted ("Zero C++ allocations in 400 automated callbacks with stages, Comp and EQ (%d counted)", allocationProbe::count.load()));
    }

    std::printf ("== Edits without clicks\n");
    {
        struct Edit { const char* name; std::function<void (VocalEngineProcessor&)> apply; };
        const std::vector<Edit> edits {
            { "module swap (Presence -> EQ)", [] (VocalEngineProcessor& p) { p.selectModule (1, ve::rack::eq); } },
            { "module swap (Texture -> Heat)", [] (VocalEngineProcessor& p) { p.selectModule (3, ve::rack::heat); } },
            { "module move (Lock <-> Presence)", [] (VocalEngineProcessor& p) { p.moveModule (0, 1); } },
            { "preset load", [] (VocalEngineProcessor& p) { p.loadPreset (0); } },
            { "scene change", [] (VocalEngineProcessor& p) { p.selectScene (1); } },
            { "A/B change", [] (VocalEngineProcessor& p) { p.selectAB (1); } },
            { "undo", [] (VocalEngineProcessor& p) { p.undo(); } },
        };
        // A pure 220 Hz sine: its own second difference is tiny, so steps and kinks show.
        std::vector<float> steady ((size_t) (1.2 * sr));
        for (size_t i = 0; i < steady.size(); ++i) steady[i] = 0.35f * (float) std::sin (2.0 * juce::MathConstants<double>::pi * 220.0 * (double) i / sr);
        const size_t editAt = (size_t) (0.6 * sr);
        for (const auto& e : edits)
        {
            VocalEngineProcessor p;
            // A quiet voicing (no doubles, no space, light colour) so steady playback is close
            // to the input tone and a step or kink at the edit stands out.
            const auto calm = [&p]
            {
                for (int k = 0; k < NumKnobs; ++k) setParam (p, knobIds[k], 0.15f);
                setParam (p, knobIds[Layers], 0.0f); setParam (p, knobIds[Space], 0.0f);
                setParam (p, pid::expression, 0.0f);
            };
            p.loadPreset (5); calm();
            // Scene 2, side B and the undo step hold a clearly different sound.
            p.selectScene (1); setParam (p, modeIds[Texture], (float) TextureGrit); setParam (p, knobIds[Texture], 0.6f); p.selectModule (1, ve::rack::eq); p.selectScene (0);
            p.selectAB (1); setParam (p, modeIds[Presence], (float) PresenceRadio); setParam (p, knobIds[Presence], 0.7f); p.selectAB (0);
            p.captureUndo(); setParam (p, modeIds[Texture], (float) TextureDigital); setParam (p, knobIds[Impact], 0.6f);
            p.prepareToPlay (sr, 256);
            juce::AudioBuffer<float> block (2, 256); juce::MidiBuffer midi;
            Render r; r.left.resize (steady.size()); r.right.resize (steady.size());
            for (size_t pos = 0; pos + 256 <= steady.size(); pos += 256)
            {
                if (pos == editAt - (editAt % 256)) e.apply (p);
                for (int ch = 0; ch < 2; ++ch) std::copy (steady.begin() + (long) pos, steady.begin() + (long) pos + 256, block.getWritePointer (ch));
                p.processBlock (block, midi);
                std::copy (block.getReadPointer (0), block.getReadPointer (0) + 256, r.left.begin() + (long) pos);
                std::copy (block.getReadPointer (1), block.getReadPointer (1) + 256, r.right.begin() + (long) pos);
            }
            const auto c = clickAround (r, editAt - (editAt % 256));
            check (c.ok(), juce::String::formatted ("No click on %s: largest 2nd difference %.4f within 60 ms of the edit (at %+.1f ms), %.4f in steady playback",
                                                    e.name, c.edit, c.whenMs, c.steady));
        }
    }
#endif // ! VE_REFERENCE_DUMP_ONLY

    std::printf ("\n%s: %d failure(s)\n", failures == 0 ? "ALL PASSED" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
