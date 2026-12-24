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
#include "../src/Assistant.h"
#include "../src/ScopePanel.h"
#include "../src/EditorPanels.h"   // UI suite (suite_ui.inc): editor lifetime, accessibility, layout
#include <juce_audio_utils/juce_audio_utils.h>
#include <atomic>
#include <functional>
#include <tuple>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#if defined (__APPLE__)
 #include <mach/mach.h>
#else
 #include <fstream>
 #include <unistd.h>
#endif

// ---- Allocation probe: counts allocations on the armed thread (audio-thread checks).
// Thread-local, so background threads (the shared tempo poller) are not counted.
// On Linux/glibc the C allocator itself is wrapped (malloc, calloc, realloc and the aligned
// allocators behind aligned operator new), so JUCE HeapBlock / Array growth is seen too;
// operator new reaches malloc and is counted there. Elsewhere only operator new is counted. ----
#if defined (__linux__) && defined (__GLIBC__)
 #define VE_PROBE_MALLOC 1
#else
 #define VE_PROBE_MALLOC 0
#endif
namespace allocationProbe { thread_local bool armed = false; std::atomic<int> count { 0 }; }
#if VE_PROBE_MALLOC
extern "C"
{
void* __libc_malloc (std::size_t);
void* __libc_calloc (std::size_t, std::size_t);
void* __libc_realloc (void*, std::size_t);
void* __libc_memalign (std::size_t, std::size_t);
void __libc_free (void*);

void* malloc (std::size_t size)
{
    if (allocationProbe::armed) allocationProbe::count.fetch_add (1);
    return __libc_malloc (size);
}
void* calloc (std::size_t count, std::size_t size)
{
    if (allocationProbe::armed) allocationProbe::count.fetch_add (1);
    return __libc_calloc (count, size);
}
void* realloc (void* p, std::size_t size)
{
    if (allocationProbe::armed) allocationProbe::count.fetch_add (1);
    return __libc_realloc (p, size);
}
void free (void* p) { __libc_free (p); }
void* memalign (std::size_t alignment, std::size_t size)
{
    if (allocationProbe::armed) allocationProbe::count.fetch_add (1);
    return __libc_memalign (alignment, size);
}
void* aligned_alloc (std::size_t alignment, std::size_t size)
{
    if (allocationProbe::armed) allocationProbe::count.fetch_add (1);
    return __libc_memalign (alignment, size);
}
int posix_memalign (void** out, std::size_t alignment, std::size_t size)
{
    if (allocationProbe::armed) allocationProbe::count.fetch_add (1);
    if (alignment < sizeof (void*) || (alignment & (alignment - 1)) != 0) return 22;   // EINVAL
    void* p = __libc_memalign (alignment, size);
    if (p == nullptr) return 12;   // ENOMEM
    *out = p;
    return 0;
}
}
#endif
void* operator new (std::size_t size)
{
#if ! VE_PROBE_MALLOC
    if (allocationProbe::armed) allocationProbe::count.fetch_add (1);
#endif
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
#if defined (__APPLE__)
    task_vm_info_data_t info {};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info (mach_task_self(), TASK_VM_INFO, (task_info_t) &info, &count) != KERN_SUCCESS) return 0;
    return info.phys_footprint;
#else
    // Linux (cloud builds): resident set size from /proc/self/statm, in pages.
    std::ifstream statm ("/proc/self/statm");
    std::uint64_t sizePages = 0, residentPages = 0;
    if (! (statm >> sizePages >> residentPages)) return 0;
    return residentPages * (std::uint64_t) sysconf (_SC_PAGESIZE);
#endif
}
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    // --snapshot <file.png> [scale] [panel]: render the editor offscreen (scale 1 or 2, default 2)
    // with a shared module in slot 7 and two macros assigned, save it, then exit. panel is
    // one of the header buttons to press first: Mixer, Studio, Scope or Assistant, or Details to
    // open Sound shaping.
    if ((argc >= 3 && argc <= 5) && (juce::String (argv[1]) == "--snapshot" || juce::String (argv[1]) == "--render-ui"))   // --render-ui: the suite CI name
    {
        const float scale = argc >= 4 ? juce::jlimit (1.0f, 3.0f, (float) std::atof (argv[3])) : 2.0f;
        VocalEngineProcessor p;
        p.loadPreset (1);
        p.selectModule (6, ve::rack::deess);
        p.setMappingTarget (0, 0, 6 * ve::rack::macroControls + 1);
        p.setMappingTarget (1, 0, 6 * ve::rack::macroControls + 2);
        setParam (p, ve::rack::macroId (0).toRawUTF8(), 0.4f);
        render512 (p, tone (2.0, 220.0, 0.6f));
        if (argc == 5 && juce::String (argv[4]) == "Details") p.editorDetails = 1;
        if (argc == 5 && juce::String (argv[4]) == "More") p.editorMore = 1;
        if (argc == 5 && juce::String (argv[4]) == "Full") { p.editorDetails = 1; p.editorMore = 1; }   // every main-screen control
        std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
        if (argc == 5)
            for (auto* child : editor->getChildren())
                if (auto* b = dynamic_cast<juce::TextButton*> (child); b != nullptr && b->getButtonText() == juce::String (argv[4]))
                { b->setToggleState (true, juce::dontSendNotification); if (b->onClick) b->onClick(); }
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
    if (argc >= 2 && juce::String (argv[1]) == "--bench-ui")
    {
        // Message-thread cost of the main screen: what one 30 Hz tick does (scope analysis and the
        // repaint of what changed), painted at 2x as on a Retina display. Software renderer, so
        // only the relative sizes carry over to CoreGraphics.
        juce::ScopedJuceInitialiser_GUI gui;
        VocalEngineProcessor p;
        p.loadPreset (0);
        render512 (p, phrasesAt (3.0, 48000.0));
        std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
        editor->setBounds (0, 0, VocalEngineEditor::baseWidth, VocalEngineEditor::baseHeight);
        std::function<juce::Component* (juce::Component*, const std::function<bool (juce::Component*)>&)> findIn;
        findIn = [&] (juce::Component* c, const std::function<bool (juce::Component*)>& f) -> juce::Component*
        {
            if (f (c)) return c;
            for (auto* child : c->getChildren()) if (auto* r = findIn (child, f)) return r;
            return nullptr;
        };
        auto* scopeView = dynamic_cast<ve::ui::LiveScope*> (findIn (editor.get(), [] (juce::Component* c) { return dynamic_cast<ve::ui::LiveScope*> (c) != nullptr; }));
        auto* knob = findIn (editor.get(), [] (juce::Component* c) { return dynamic_cast<ve::ui::ParamSlider*> (c) != nullptr && c->getTitle() == knobNames[0]; });
        auto timeMs = [] (int n, const std::function<void()>& f)
        {
            f();   // warm up
            const auto t0 = juce::Time::getHighResolutionTicks();
            for (int i = 0; i < n; ++i) f();
            return 1000.0 * juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0) / n;
        };
        auto region = [&] (juce::Component* c) { return editor->getLocalArea (c, c->getLocalBounds()); };
        const double full = timeMs (10, [&] { (void) editor->createComponentSnapshot (editor->getLocalBounds(), true, 2.0f); });
        // What a playing tick analyses: the waveform every frame, the pitch readout every 4th.
        ve::scope::PitchReader reader;
        ve::scope::Frame frame;
        int tick = 0;
        const double analysis = timeMs (60, [&] { ve::scope::capture (p.scopeTap, 48000.0, ve::scope::timebasesMs[2], ve::scope::TriggerSource::Dry, reader, frame, (tick++ % 4) == 0); });
        juce::ignoreUnused (scopeView);
        const double scopePaint = scopeView != nullptr ? timeMs (30, [&] { (void) editor->createComponentSnapshot (region (scopeView), true, 2.0f); }) : -1.0;
        const double knobPaint = knob != nullptr ? timeMs (60, [&] { (void) editor->createComponentSnapshot (region (knob), true, 2.0f); }) : -1.0;
        double mapPaint = -1.0;
        if (auto* mapKey = dynamic_cast<juce::Button*> (findIn (editor.get(), [] (juce::Component* c) { auto* b = dynamic_cast<juce::TextButton*> (c); return b != nullptr && b->getButtonText() == "Map"; })))
        {
            mapKey->setToggleState (true, juce::sendNotificationSync);
            if (mapKey->onClick) mapKey->onClick();
            if (auto* map = findIn (editor.get(), [] (juce::Component* c) { return dynamic_cast<ve::ui::MapPad*> (c) != nullptr && c->isVisible(); }))
                mapPaint = timeMs (30, [&] { (void) editor->createComponentSnapshot (region (map), true, 2.0f); });
        }
        std::printf ("BENCH-UI full editor paint %.2f ms; per tick: scope analysis %.2f ms, scope repaint %.2f ms, map repaint %.2f ms, one knob repaint %.2f ms; "
                     "tick with scope + 6 knobs %.2f ms (%.0f%% of a core at 30 Hz)\n",
                     full, analysis, scopePaint, mapPaint, knobPaint, analysis + scopePaint + 6.0 * knobPaint,
                     3.0 * (analysis + scopePaint + 6.0 * knobPaint));
        return 0;
    }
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
            for (int i = 0; i < instances; ++i)
            {
                procs.push_back (std::make_unique<VocalEngineProcessor>());
                procs.back()->loadPreset (0);
                // VE_BENCH_EMPTY="0,3" empties those rack slots, to find which module costs what.
                if (const char* empty = std::getenv ("VE_BENCH_EMPTY"))
                    for (const auto& slot : juce::StringArray::fromTokens (empty, ",", ""))
                        procs.back()->selectModule (slot.getIntValue(), ve::rack::empty);
            }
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

    std::printf ("== No pitch correction: a note 40 cents flat of A3 stays where it was sung\n");
    {
        // Up to v0.3 the second knob (Lock) pulled this note onto A3. Now nothing may move it:
        // not the presets, not every processing knob at full, not the key and scale.
        const auto flat = tone (4.0, 220.0 * std::exp2 (-40.0 / 1200.0), 0.4f);
        auto setup = [] (VocalEngineProcessor& p, bool full)
        {
            p.loadPreset (2);
            setParam (p, pid::key, 9.0f);
            setParam (p, pid::scale, 0.0f);
            setParam (p, modeIds[Layers], (float) LayersOff);
            setParam (p, knobIds[Space], 0.0f);
            setParam (p, pid::expression, 0.0f);
            if (! full) return;
            setParam (p, knobIds[Impact], 1.0f);
            setParam (p, knobIds[Presence], 1.0f);
            setParam (p, knobIds[Texture], 0.6f);
            setParam (p, modeIds[Motion], (float) MotionTremolo);   // the Motion mode that changes level only
            setParam (p, knobIds[Motion], 1.0f);
            for (int d = 0; d < detailsPerKnob; ++d) setParam (p, detailId (Motion, d).toRawUTF8(), 1.0f);
        };
        VocalEngineProcessor plain, full;
        setup (plain, false);
        setup (full, true);
        const auto rp = render512 (plain, flat), rf = render512 (full, flat);
        const size_t from = (size_t) (2.0 * sr), to = flat.size();
        const double hzPlain = measurePitch (rp.left, rp.right, from, to);
        const double hzFull = measurePitch (rf.left, rf.right, from, to);
        check (std::abs (cents (hzPlain, 220.0) + 40.0) < 5.0, juce::String::formatted ("Clean Rap preset: output %.2f Hz, %+.1f cents from A3 (input is -40)", hzPlain, cents (hzPlain, 220.0)));
        check (std::abs (cents (hzFull, 220.0) + 40.0) < 5.0, juce::String::formatted ("Impact, Presence, Motion at 100%%, Texture 60%%: output %.2f Hz, %+.1f cents from A3 (input is -40)", hzFull, cents (hzFull, 220.0)));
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
        check (chain, "Default rack: Presence, Impact, Texture, Motion, Layers, Space, then two empty slots");

        juce::AudioBuffer<float> block (2, 512); juce::MidiBuffer midi;
        auto run = [&] (int blocks) { for (int i = 0; i < blocks; ++i) { block.clear(); p.processBlock (block, midi); } };
        run (2);
        const int base = p.getLatencyForQuality (QualityTracking);
        p.moveModule (0, 1); p.moveModule (1, 1); p.moveModule (2, 1); p.moveModule (3, 1); p.moveModule (4, 1);   // Presence to slot 6
        run (2);
        const int moved = p.getLatencyForQuality (QualityTracking);
        for (int s = 0; s < 6; ++s) p.setSlotBypass (s, true);
        run (2);
        const int bypassed = p.getLatencyForQuality (QualityTracking);
        check (base == moved && moved == bypassed && base > 0,
               juce::String::formatted ("Latency %d samples with the default chain, %d with Presence moved to slot 6, %d with every slot bypassed", base, moved, bypassed));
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
        p.getStateInformation (after);
        check (rejected == total && after == before,
               juce::String::formatted ("%d/%d malformed states rejected (random bytes, truncations), state unchanged", rejected, total));
        // S1: a newer version, an out-of-range value, an unknown parameter ID, a missing
        // section and an unknown selection are understandable damage: loaded with repairs and
        // reported (they were refused wholesale before), with every value legal.
        int repaired = 0, edits = 0;
        auto edited = [&] (const std::function<void (juce::ValueTree&)>& edit)
        {
            auto tree = juce::ValueTree::readFromData (good.getData(), good.getSize());
            edit (tree);
            juce::MemoryOutputStream out; tree.writeToStream (out);
            ++edits;
            const bool loaded = p.restoreState (out.getData(), (int) out.getDataSize()).wasOk();
            bool legal = true;
            for (auto* prm : p.getParameters())
                if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (prm))
                {
                    const float v = ranged->convertFrom0to1 (ranged->getValue());
                    legal = legal && std::isfinite (v) && v >= ranged->getNormalisableRange().start && v <= ranged->getNormalisableRange().end;
                }
            if (loaded && legal && p.getLastStateLoadReport().outcome == VocalEngineProcessor::StateLoadReport::Outcome::repaired) ++repaired;
            p.restoreState (before.getData(), (int) before.getSize());
        };
        edited ([] (juce::ValueTree& t) { t.setProperty ("version", 99, nullptr); });
        edited ([] (juce::ValueTree& t) { t.getChild (0).getChild (0).setProperty ("value", 1.0e9, nullptr); });
        edited ([] (juce::ValueTree& t) { t.getChild (0).getChild (0).setProperty ("id", "no_such_parameter", nullptr); });
        edited ([] (juce::ValueTree& t) { t.removeChild (1, nullptr); });
        edited ([] (juce::ValueTree& t) { t.setProperty ("scene", 7, nullptr); });
        p.getStateInformation (after);
        check (repaired == edits && after == before,
               juce::String::formatted ("%d/%d damaged states (newer version, value out of range, unknown id, missing section, bad scene) loaded with repairs and reported", repaired, edits));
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

    // =============================================================================
    // v0.3
    // =============================================================================
    auto presetIndex = [] (const char* name)
    {
        const auto& presets = factoryPresets();
        for (size_t i = 0; i < presets.size(); ++i) if (presets[i].name == name) return (int) i;
        return 0;
    };
    auto rmsRange = [] (const std::vector<float>& v, size_t from, size_t to)
    {
        double e = 0;
        for (size_t i = from; i < to; ++i) e += (double) v[i] * v[i];
        return (float) std::sqrt (e / (double) std::max<size_t> (1, to - from));
    };
    // Energy at one frequency (Goertzel), normalised by length.
    auto goertzel = [] (const std::vector<float>& v, size_t from, size_t to, double hz)
    {
        const double w = juce::MathConstants<double>::twoPi * hz / sr, c = 2.0 * std::cos (w);
        double s1 = 0, s2 = 0;
        for (size_t i = from; i < to; ++i) { const double s0 = v[i] + c * s1 - s2; s2 = s1; s1 = s0; }
        return std::sqrt (s1 * s1 + s2 * s2 - c * s1 * s2) / (double) (to - from);
    };

    std::printf ("== Layers: harmony, choir, wide\n");
    {
        VocalEngineProcessor p;
        p.loadPreset (presetIndex ("Harmonic Backing"));
        setParam (p, pid::key, 0.0f);     // C
        setParam (p, pid::scale, 1.0f);   // major
        setParam (p, knobIds[Layers], 0.8f);
        setParam (p, pid::expression, 0.0f);
        const auto r = render512 (p, tone (3.0, 220.0, 0.4f));
        const auto view = p.liveView.load();
        bool third = false;
        for (int n : view.harmonyNotes) third = third || n == 60;
        // A3 in C major: the diatonic third above is C4 (261.6 Hz), not C#4 (277.2 Hz).
        const size_t from = (size_t) (1.5 * sr), to = (size_t) (2.9 * sr);
        const double c4 = goertzel (r.left, from, to, 261.63), cs4 = goertzel (r.left, from, to, 277.18);
        check (third && c4 > 4.0 * cs4,
               juce::String::formatted ("Harmony on A3 in C major: voices at %s, energy C4 %.2e vs C#4 %.2e (lead %d)",
                                        juce::String (view.harmonyNotes[0]) .toRawUTF8(), c4, cs4, view.leadNote));
    }
    {
        VocalEngineProcessor dryP, choirP;
        for (auto* p : { &dryP, &choirP }) { p->loadPreset (presetIndex ("Choir Backing")); setParam (*p, knobIds[Space], 0.0f); setParam (*p, pid::expression, 0.0f); }
        setParam (dryP, knobIds[Layers], 0.0f);
        setParam (choirP, knobIds[Layers], 0.9f);
        const auto input = tone (3.0, 196.0, 0.4f);
        const auto a = render512 (dryP, input), b = render512 (choirP, input);
        std::vector<float> sideA (a.left.size()), sideB (b.left.size());
        for (size_t i = 0; i < sideA.size(); ++i) { sideA[i] = 0.5f * (a.left[i] - a.right[i]); sideB[i] = 0.5f * (b.left[i] - b.right[i]); }
        const size_t from = (size_t) (1.0 * sr), to = (size_t) (2.9 * sr);
        const float widthDry = rmsRange (sideA, from, to) / std::max (1e-9f, rmsRange (a.left, from, to));
        const float widthChoir = rmsRange (sideB, from, to) / std::max (1e-9f, rmsRange (b.left, from, to));
        float diff = 0;
        for (size_t i = from; i < to; ++i) diff += std::abs (a.left[i] - b.left[i]);
        check (widthChoir > 0.15f && widthChoir > widthDry + 0.1f && diff / (float) (to - from) > 1e-3f,
               juce::String::formatted ("Choir adds a stereo ensemble: side/left %.2f (Layers 0: %.2f)", widthChoir, widthDry));
    }
    {
        VocalEngineProcessor p;
        p.loadPreset (presetIndex ("Stereo Melodic"));
        setParam (p, knobIds[Layers], 1.0f);
        setParam (p, knobIds[Space], 0.0f);
        const auto r = render512 (p, tone (3.0, 220.0, 0.4f));
        const size_t from = (size_t) (1.0 * sr), to = (size_t) (2.9 * sr);
        std::vector<float> mid (r.left.size());
        for (size_t i = 0; i < mid.size(); ++i) mid[i] = 0.5f * (r.left[i] + r.right[i]);
        const float l = rmsRange (r.left, from, to), rr = rmsRange (r.right, from, to);
        const float ratio = rmsRange (mid, from, to) / std::sqrt (0.5f * (l * l + rr * rr));
        check (ratio > 0.75f, juce::String::formatted ("Wide layers stay mono-compatible: mono sum at %.1f dB of the stereo level", 20.0f * std::log10 (ratio)));
    }

    std::printf ("== Space: reverb tail, delay throws, atmosphere\n");
    {
        auto tail = [&] (float space)
        {
            VocalEngineProcessor p;
            p.loadPreset (presetIndex ("Atmospheric"));
            setParam (p, knobIds[Space], space);
            setParam (p, knobIds[Layers], 0.0f);
            auto input = tone (0.6, 220.0, 0.5f);
            input.resize ((size_t) (2.6 * sr), 0.0f);
            const auto r = render512 (p, input);
            return 20.0f * std::log10 (std::max (1e-9f, rmsRange (r.left, (size_t) (0.9 * sr), (size_t) (1.6 * sr)))
                                       / std::max (1e-9f, rmsRange (r.left, (size_t) (0.2 * sr), (size_t) (0.55 * sr))));
        };
        const float wet = tail (0.85f), dry = tail (0.0f);
        check (wet > -40.0f && wet > dry + 20.0f,
               juce::String::formatted ("Reverb tail 0.3-1.0 s after the note: %.1f dB with Space 85%%, %.1f dB with Space 0", wet, dry));
    }
    {
        VocalEngineProcessor p;
        p.loadPreset (presetIndex ("Drowned Ad-Libs"));
        setParam (p, modeIds[Space], (float) SpaceEcho);
        setParam (p, knobIds[Space], 0.7f);
        std::vector<float> input;
        for (int k = 0; k < 4; ++k)
        {
            const auto t = tone (0.7, 196.0 * std::exp2 (k / 12.0), 0.5f);
            input.insert (input.end(), t.begin(), t.end());
            input.resize (input.size() + (size_t) (0.7 * sr), 0.0f);
        }
        render512 (p, input);
        const int throws = p.liveView.load().throws;
        check (throws >= 3, juce::String::formatted ("Delay throws: %d fired after 4 phrases in Echo mode", throws));
    }

    std::printf ("== Mixer\n");
    {
        auto renderWith = [&] (const std::function<void (VocalEngineProcessor&)>& setup)
        {
            VocalEngineProcessor p;
            p.loadPreset (presetIndex ("Vintage Double"));
            setParam (p, knobIds[Space], 0.5f);
            setup (p);
            return render512 (p, tone (2.0, 220.0, 0.4f));
        };
        const auto all = renderWith ([] (VocalEngineProcessor& p) { for (int b = 0; b < NumBuses; ++b) setParam (p, busId (b, BusMute).toRawUTF8(), 1.0f); });
        const auto solo = renderWith ([] (VocalEngineProcessor& p) { setParam (p, busId (BusLead, BusSolo).toRawUTF8(), 1.0f); });
        const auto others = renderWith ([] (VocalEngineProcessor& p) { for (int b = 1; b < NumBuses; ++b) setParam (p, busId (b, BusMute).toRawUTF8(), 1.0f); });
        const auto normal = renderWith ([] (VocalEngineProcessor&) {});
        const size_t from = (size_t) (0.5 * sr), to = all.left.size();
        float soloDiff = 0, normalDiff = 0;
        for (size_t i = from; i < to; ++i) { soloDiff = std::max (soloDiff, std::abs (solo.left[i] - others.left[i])); normalDiff = std::max (normalDiff, std::abs (normal.left[i] - others.left[i])); }
        const float silent = 20.0f * std::log10 (std::max (1e-9f, rmsRange (all.left, from, to)));
        check (silent < -80.0f, juce::String::formatted ("Every bus muted: output %.1f dBFS", silent));
        check (soloDiff < 1.0e-4f && normalDiff > 1.0e-2f,
               juce::String::formatted ("Solo Lead equals muting every other bus (max difference %.2e; with nothing muted %.2e)", soloDiff, normalDiff));
    }

    std::printf ("== Presets: morph, Smart Lock, pins\n");
    {
        VocalEngineProcessor p;
        p.loadPreset (presetIndex ("Clean Rap"));
        setParam (p, pid::morphTarget, (float) presetIndex ("Atmospheric"));
        setParam (p, pid::expression, 0.0f);
        // A pure tone; the morph sweeps 0 -> 1 across the middle two seconds.
        const auto input = tone (4.0, 220.0, 0.35f);
        p.prepareToPlay (sr, 256);
        juce::AudioBuffer<float> block (2, 256); juce::MidiBuffer midi;
        std::vector<float> out (input.size());
        for (size_t pos = 0; pos + 256 <= input.size(); pos += 256)
        {
            const float t = (float) pos / (float) sr;
            setParam (p, pid::morphAmount, juce::jlimit (0.0f, 1.0f, (t - 1.0f) / 2.0f));
            for (int ch = 0; ch < 2; ++ch) std::copy (input.begin() + (long) pos, input.begin() + (long) pos + 256, block.getWritePointer (ch));
            p.processBlock (block, midi);
            std::copy (block.getReadPointer (0), block.getReadPointer (0) + 256, out.begin() + (long) pos);
        }
        auto maxD2 = [&] (size_t from, size_t to) { float m = 0; for (size_t i = from + 1; i + 1 < to; ++i) m = std::max (m, std::abs (out[i + 1] - 2 * out[i] + out[i - 1])); return m; };
        const float before = maxD2 ((size_t) (0.5 * sr), (size_t) (1.0 * sr)), after = maxD2 ((size_t) (3.4 * sr), (size_t) (3.9 * sr));
        const float during = maxD2 ((size_t) (1.0 * sr), (size_t) (3.0 * sr));
        check (during < 2.5f * std::max (before, after),
               juce::String::formatted ("Morph Clean Rap -> Atmospheric without clicks: largest 2nd difference %.4f (static %.4f / %.4f)", during, before, after));
    }
    {
        VocalEngineProcessor p;
        p.loadPreset (0);
        setParam (p, knobIds[Impact], 0.91f);
        setParam (p, modeIds[Impact], (float) ImpactSmooth);
        setParam (p, detailId (Impact, 0).toRawUTF8(), 0.8f);
        setParam (p, busId (BusLead, BusLevel).toRawUTF8(), -4.0f);
        setParam (p, smartLockId (SmartImpact).toRawUTF8(), 1.0f);
        setParam (p, smartLockId (SmartMixer).toRawUTF8(), 1.0f);
        const int target = presetIndex ("Clean Pop");
        p.loadPreset (target);
        const auto& preset = factoryPresets()[(size_t) target];
        const bool kept = std::abs (p.value (knobIds[Impact]) - 0.91f) < 0.01f && juce::roundToInt (p.value (modeIds[Impact])) == ImpactSmooth
                       && std::abs (p.value (detailId (Impact, 0)) - 0.8f) < 0.01f && std::abs (p.value (busId (BusLead, BusLevel)) + 4.0f) < 0.05f;
        const bool loaded = std::abs (p.value (knobIds[Texture]) - preset.knobs[Texture]) < 0.01f;
        check (kept && loaded, "Smart Lock keeps Impact (knob, mode, details) and the mixer while the rest of the preset loads");
    }
    {
        VocalEngineProcessor p;
        p.loadPreset (presetIndex ("Atmospheric"));
        setParam (p, knobIds[Space], 1.0f);
        p.setPinned ((int) EP::ReverbSend, 0.05f);
        render512 (p, tone (0.5, 220.0, 0.3f));
        const float send = at (p.liveView.load().settings, EP::ReverbSend);
        check (std::abs (send - 0.05f) < 1e-4f, juce::String::formatted ("A pinned setting holds against the knob: Reverb Send %.3f with Space at 100%%", send));
    }

    std::printf ("== State v3 and v0.2 migration\n");
    {
        juce::MemoryBlock blob;
        {
            VocalEngineProcessor p;
            p.loadPreset (presetIndex ("Drill"));
            setParam (p, detailId (Presence, 3).toRawUTF8(), 0.77f);
            setParam (p, busId (BusChoir, BusPan).toRawUTF8(), -0.4f);
            p.setPinned ((int) EP::Warmth, 2.5f);
            p.getStateInformation (blob);
        }
        VocalEngineProcessor q;
        const bool ok = q.restoreState (blob.getData(), (int) blob.getSize()).wasOk();
        const auto arch = q.workingArch();
        check (ok && std::abs (arch.overrides[(size_t) EP::Warmth] - 2.5f) < 1e-4f && std::abs (q.value (detailId (Presence, 3)) - 0.77f) < 0.01f
                  && std::abs (q.value (busId (BusChoir, BusPan)) + 0.4f) < 0.01f && q.presetDisplayName() == "Drill",
               "v3 state keeps details, mixer, pins and the preset's architecture");

        // A v0.2 session: version 2, no ARCH, only v0.2 parameters.
        juce::StringArray v3Only;
        for (int k = 0; k < NumKnobs; ++k) for (int d = 0; d < detailsPerKnob; ++d) v3Only.add (detailId (k, d));
        for (int b = 0; b < NumBuses; ++b) for (int prop = 0; prop < NumBusProps; ++prop) if (busHasProp (b, prop)) v3Only.add (busId (b, prop));
        for (int c = 0; c < NumSmartLocks; ++c) v3Only.add (smartLockId (c));
        v3Only.addArray ({ pid::morphAmount, pid::morphTarget, pid::abMatch });
        auto tree = juce::ValueTree::readFromData (blob.getData(), blob.getSize());
        tree.setProperty ("version", 2, nullptr);
        tree.setProperty ("preset", 2, nullptr);
        std::function<void (juce::ValueTree)> strip = [&] (juce::ValueTree t)
        {
            for (int i = t.getNumChildren(); --i >= 0;)
            {
                auto c = t.getChild (i);
                if (c.hasType ("ARCH") || (c.hasType ("PARAM") && v3Only.contains (c.getProperty ("id").toString()))) t.removeChild (i, nullptr);
                else strip (c);
            }
            if (t.hasProperty ("preset")) t.setProperty ("preset", 2, nullptr);
        };
        strip (tree);
        auto params = tree.getChildWithName (q.apvts.state.getType());
        params.getChildWithProperty ("id", knobIds[Impact]).setProperty ("value", 0.37f, nullptr);
        juce::MemoryOutputStream v2;
        tree.writeToStream (v2);
        VocalEngineProcessor m;
        const auto r = m.restoreState (v2.getData(), (int) v2.getDataSize());
        check (r.wasOk() && std::abs (m.value (knobIds[Impact]) - 0.37f) < 0.01f && std::abs (m.value (detailId (Presence, 3)) - 0.5f) < 0.01f
                  && m.presetDisplayName() == factoryPresets()[2].name,
               "v0.2 session migrates: its values kept, v0.3 controls at defaults, architecture from its preset (" + r.getErrorMessage() + ")");
    }

    std::printf ("== Assistant\n");
    {
        VocalEngineProcessor p;
        p.loadPreset (presetIndex ("Clean Rap"));
        render512 (p, tone (0.3, 220.0, 0.3f));
        const auto ctx = assistant::contextFrom (p);
        const auto s = assistant::describe ("Make it warmer and a bit wider, with harmonies, way more reverb, less sibilant, in C minor", ctx);
        auto has = [&s] (const juce::String& id, std::function<bool (float)> ok)
        {
            for (const auto& e : s.plan) if (e.id == id && ok (e.value)) return true;
            return false;
        };
        const bool good = has (modeIds[Layers], [] (float v) { return juce::roundToInt (v) == LayersHarmony; })
                       && has (detailId (Texture, 0), [&] (float v) { return v > ctx.details[Texture * detailsPerKnob]; })
                       && has (knobIds[Space], [&] (float v) { return v > ctx.knobs[Space] + 0.2f; })
                       && has (pid::key, [] (float v) { return juce::roundToInt (v) == 0; })
                       && has (pid::scale, [] (float v) { return juce::roundToInt (v) == 2; })
                       && has ("Deess", [&] (float v) { return v > at (ctx.settings, EP::Deess); });
        check (good, "Describe: \"warmer, a bit wider, harmonies, way more reverb, less sibilant, in C minor\" -> " + juce::String ((int) s.plan.size()) + " changes, all expected ones present");

        const auto before = p.currentSnapshot();
        const auto done = p.applyPlan (s.plan);
        const bool applied = juce::roundToInt (p.value (modeIds[Layers])) == LayersHarmony && std::isfinite (p.workingArch().overrides[(size_t) EP::Deess]);
        p.undo();
        const bool undone = juce::roundToInt (p.value (modeIds[Layers])) == juce::roundToInt (assistant::valueIn (before, modeIds[Layers]))
                         && ! std::isfinite (p.workingArch().overrides[(size_t) EP::Deess]);
        check (applied && undone && done.size() == (int) s.plan.size(), "A plan applies in one step and one undo reverts all of it");

        int nonEmpty = 0;
        for (int i = 0; i < (int) assistant::builtInActions().size(); ++i) nonEmpty += assistant::quickAction (i, ctx).plan.empty() ? 0 : 1;
        check (nonEmpty >= (int) assistant::builtInActions().size() - 1,
               juce::String::formatted ("Quick Actions: %d of %d propose changes from Clean Rap", nonEmpty, (int) assistant::builtInActions().size()));

        auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("ve-test-" + juce::String (juce::Random::getSystemRandom().nextInt64()));
        {
            assistant::CustomActions actions (tmp.getChildFile ("qa.json"));
            actions.add ({ "Dark verb", "darker with a big hall", {} });
            assistant::CustomActions reread (tmp.getChildFile ("qa.json"));
            const auto run = reread.list().size() == 1 ? reread.run (0, ctx) : assistant::Suggestion {};
            bool hall = false;
            for (const auto& e : run.plan) hall = hall || (e.id == modeIds[Space] && juce::roundToInt (e.value) == SpaceHall);
            check (hall, "Custom Quick Action saved, reloaded and run");

            assistant::TasteModel taste (tmp.getChildFile ("taste.json"));
            auto brighter = p.currentSnapshot();
            brighter.getChildWithProperty ("id", knobIds[Presence]).setProperty ("value", std::min (1.0f, ctx.knobs[Presence] + 0.3f), nullptr);
            // Four separate comparisons (a repeated click on one comparison counts once).
            for (int i = 0; i < 4; ++i)
            {
                brighter.getChildWithProperty ("id", knobIds[Presence]).setProperty ("value", std::min (1.0f, ctx.knobs[Presence] + 0.2f + 0.05f * (float) i), nullptr);
                taste.recordChoice (brighter, p.currentSnapshot());
            }
            const auto lean = taste.suggest (assistant::contextFrom (p));
            bool morePresence = false;
            for (const auto& e : lean.plan) morePresence = morePresence || (e.id == knobIds[Presence] && e.value > p.value (knobIds[Presence]));
            check (morePresence, "Learning through listening: after preferring the brighter side, it suggests more Presence");
        }
        tmp.deleteRecursively();
    }
    {
        // Synthetic singing: notes of A natural minor, exactly in tune vs. drifting +-30 cents.
        auto sing = [] (float drift, bool reverb)
        {
            const int notes[] = { 57, 60, 64, 62, 60, 59, 57, 64, 65, 64, 62, 60, 57, 69, 67, 64 };
            juce::Random rng (5);
            juce::AudioBuffer<float> b (2, (int) (sr * 8.0));
            b.clear();
            double phase = 0;
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const int idx = (int) ((double) i / (sr * 0.5));
                const double local = std::fmod ((double) i / sr, 0.5);
                const double cents = drift * std::sin (juce::MathConstants<double>::twoPi * 0.9 * (double) i / sr + idx);
                const double hz = 440.0 * std::exp2 ((notes[idx % 16] - 69 + cents / 100.0) / 12.0);
                const float env = (float) std::min (1.0, local / 0.02) * (float) std::min (1.0, (0.42 - local) / 0.03);
                const float s = local < 0.42 ? harmonicSample (phase, hz) * 0.4f * std::max (0.0f, env) : 0.0f;
                b.setSample (0, i, s);
                b.setSample (1, i, s);
            }
            if (reverb)
            {
                std::vector<float> ir ((size_t) (sr * 1.2));
                for (size_t k = 0; k < ir.size(); ++k) ir[k] = (rng.nextFloat() * 2 - 1) * std::exp (-6.9f * (float) k / (float) (sr * 1.2)) * 0.02f;
                juce::AudioBuffer<float> wet (2, b.getNumSamples());
                wet.clear();
                const float* x = b.getReadPointer (0);
                for (int i = 0; i < b.getNumSamples(); i += 1)
                    if (x[i] != 0.0f)
                        for (size_t k = 0; k < ir.size(); k += 3)
                            if (i + (int) k < wet.getNumSamples()) wet.addSample ((int) (k % 2), i + (int) k, x[i] * ir[k] * 3.0f);
                b.addFrom (0, 0, wet, 0, 0, b.getNumSamples());
                b.addFrom (1, 0, wet, 1, 0, b.getNumSamples());
            }
            return b;
        };
        const auto tight = assistant::analyse (sing (0.0f, false), sr);
        const auto loose = assistant::analyse (sing (30.0f, false), sr);
        check (tight.pitchSpreadCents >= 0 && tight.pitchSpreadCents < 6.0f && loose.pitchSpreadCents > tight.pitchSpreadCents + 6.0f,
               juce::String::formatted ("Pitch tightness: %.1f cents in tune, %.1f cents drifting", tight.pitchSpreadCents, loose.pitchSpreadCents));
        check (tight.key == 9 && tight.scale == 2,
               "Key detection: A natural minor melody read as " + (tight.key >= 0 ? keyNames()[tight.key] + " " + scaleNames()[tight.scale] : juce::String ("unclear")));
        const auto wet = assistant::analyse (sing (0.0f, true), sr);
        check (wet.reverb > tight.reverb + 0.2f && wet.width > tight.width + 0.05f,
               juce::String::formatted ("Reference analysis sees reverb (%.2f vs dry %.2f) and width (%.2f vs %.2f)", wet.reverb, tight.reverb, wet.width, tight.width));
        VocalEngineProcessor p;
        const auto s = assistant::matchReference (tight, assistant::contextFrom (p));
        bool motionTouched = false, keySet = false;
        for (const auto& e : s.plan)
        {
            motionTouched = motionTouched || e.id == modeIds[Motion] || e.id == knobIds[Motion];
            keySet = keySet || (e.id == pid::key && juce::roundToInt (e.value) == 9);
        }
        check (! motionTouched && keySet, "Match a Reference: a hard-tuned reference sets the key (for the harmonies) and adds no effect to imitate tuning");
    }

    std::printf ("== Audio thread (v0.3 engines)\n");
    {
        VocalEngineProcessor p;
        p.loadPreset (presetIndex ("Experimental Vox"));
        setParam (p, modeIds[Space], (float) SpaceAtmosphere);
        setParam (p, pid::morphTarget, (float) presetIndex ("Choir Backing"));
        p.prepareToPlay (sr, 256);
        juce::AudioBuffer<float> block (2, 256); juce::MidiBuffer midi;
        juce::Random rng (11);
        auto feed = [&] (int b) { for (int ch = 0; ch < 2; ++ch) for (int i = 0; i < 256; ++i) block.setSample (ch, i, 0.3f * std::sin ((float) (b * 256 + i) * 0.03f)); };
        for (int b = 0; b < 80; ++b) { feed (b); p.processBlock (block, midi); }
        allocationProbe::count = 0;
        for (int b = 0; b < 400; ++b)
        {
            for (int k = 0; k < NumKnobs; ++k) setParam (p, knobIds[k], rng.nextFloat());
            setParam (p, pid::morphAmount, rng.nextFloat());
            setParam (p, detailId (rng.nextInt (NumKnobs), rng.nextInt (detailsPerKnob)).toRawUTF8(), rng.nextFloat());
            setParam (p, busId (rng.nextInt (NumBuses), BusLevel).toRawUTF8(), -20.0f + 20.0f * rng.nextFloat());
            if (b % 40 == 0) setParam (p, modeIds[Layers], (float) (1 + (b / 40) % 4));
            feed (b);
            allocationProbe::armed = true;
            p.processBlock (block, midi);
            allocationProbe::armed = false;
        }
        check (allocationProbe::count.load() == 0,
               juce::String::formatted ("Zero allocations with Vox lock, every Layers mode, Atmosphere, morph, details and mixer automated (%d counted)", allocationProbe::count.load()));
    }

    std::printf ("== Edits without clicks\n");
    {
        struct Edit { const char* name; std::function<void (VocalEngineProcessor&)> apply; };
        const std::vector<Edit> edits {
            { "module swap (Presence -> EQ)", [] (VocalEngineProcessor& p) { p.selectModule (1, ve::rack::eq); } },
            { "module swap (Texture -> Heat)", [] (VocalEngineProcessor& p) { p.selectModule (3, ve::rack::heat); } },
            { "module move (Presence <-> Impact)", [] (VocalEngineProcessor& p) { p.moveModule (0, 1); } },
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
    // Area suites: each file is a block of main() and may use every helper above.
    #include "suite_state.inc"
    #include "suite_dsp.inc"
    #include "suite_assistant.inc"
    #include "suite_ui.inc"
    #include "suite_merge.inc"
    #include "suite_scope.inc"
#endif // ! VE_REFERENCE_DUMP_ONLY

    std::printf ("\n%s: %d failure(s)\n", failures == 0 ? "ALL PASSED" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
