// StemDeckNativeStems: the desktop app's stem path with native Core ML (SCNet) on.
// Manual, not in ctest: it needs a real song (argv[1], 44.1 kHz WAV, 2 min or longer).
//
// Through MainPluginProcessor, as the app does it (load a song, ask for AI stems):
//   1. time from the request to the first NEURAL window under the playhead, and after
//      a jump to a place not yet separated;
//   2. a hot cue's region is separated before the song between the playhead and it;
//   3. the processor is destroyed mid-separation: it returns promptly, no crash;
//   4. with a broken Core ML model, the same request falls back to ONNX.
// Every phase separates into its own sandbox cache (SATTARI_STEMDECK_STEM_CACHE), so
// nothing is reused from the user's cache and nothing is left in it.
// Times depend on the machine's load: the load average is printed with each.

#include "MainPluginProcessor.h"
#include "AppleStemSupport.h"
#include <cstdlib>
#include <iomanip>
#include <iostream>

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
void note (const juce::String& s) { std::cout << "  ..   " << s << std::endl; }
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
double nowMs() { return juce::Time::getMillisecondCounterHiRes(); }
juce::String load()
{
    double avg[3] {};
    return getloadavg (avg, 3) > 0 ? "load " + juce::String (avg[0], 0) : juce::String ("load ?");
}

constexpr double kRate = 44100.0;
constexpr int kBlock = 512;

struct Rig
{
    explicit Rig (const juce::File& cache)
    {
        setenv ("SATTARI_STEMDECK_STEM_CACHE", cache.getFullPathName().toRawUTF8(), 1);
        p = std::make_unique<MainPluginProcessor>();
        p->prepareToPlay (kRate, kBlock);
    }
    // Blocks keep the deck's queued seeks applied; the deck is stopped, so the
    // playhead stays where it was put.
    void run (int blocks)
    {
        juce::AudioBuffer<float> audio (2, kBlock);
        juce::MidiBuffer midi;
        for (int b = 0; b < blocks; ++b) { audio.clear(); p->processBlock (audio, midi); }
        p->serviceDeferredActions();
    }
    bool loadSong (const juce::File& song)
    {
        p->loadDeckFileAsync (0, song, false);
        for (int i = 0; i < 1500 && p->getDeckPath (0) != song.getFullPathName(); ++i) pump (20);
        for (int i = 0; i < 500 && p->deckAt (0).getLoadedAudio() == nullptr; ++i) pump (20);
        return p->deckAt (0).getLoadedAudio() != nullptr;
    }
    void seek (double seconds) { p->seekDeckSeconds (0, seconds); run (4); }
    double length() const
    {
        const auto a = p->deckAt (0).getLoadedAudio();
        return a ? a->numSourceSamples() / a->sourceSampleRate : 0.0;
    }
    // Is a neural (not fast-tier) window, or the full neural set, under `seconds`?
    // kind: 0 any neural, 1 Core ML (direct mode), 2 ONNX (preview mode).
    bool neuralAt (double seconds, int kind = 0) const
    {
        const auto lane = p->deckAt (0).getStemAudio (DeckPlayer::drumsStem);
        if (lane == nullptr) return false;
        if (lane->progressive == nullptr) return lane->numSourceSamples() > 0;   // the full set
        const auto& buffer = *lane->progressive;
        if (kind == 1 && ! buffer.directStemPlayback) return false;
        if (kind == 2 && buffer.directStemPlayback) return false;
        const auto at = (juce::int64) (seconds * buffer.sampleRate);
        for (const auto& w : buffer.windows)
            if (! w->fast && at >= w->start && at < w->end()) return true;
        return false;
    }
    bool fastAt (double seconds) const
    {
        const auto lane = p->deckAt (0).getStemAudio (DeckPlayer::drumsStem);
        if (lane == nullptr || lane->progressive == nullptr) return false;
        const auto at = (juce::int64) (seconds * lane->progressive->sampleRate);
        for (const auto& w : lane->progressive->windows)
            if (w->fast && at >= w->start && at < w->end()) return true;
        return false;
    }
    // Seconds until `ready` holds (pumping the message thread), or -1 after `limitS`.
    double waitFor (const std::function<bool()>& ready, double limitS)
    {
        const double t0 = nowMs();
        while (nowMs() - t0 < limitS * 1000.0)
        {
            run (1);
            pump (10);
            if (ready()) return (nowMs() - t0) / 1000.0;
        }
        return -1.0;
    }
    std::unique_ptr<MainPluginProcessor> p;
};

juce::String secs (double);

// With no Core ML here (forced off, or an Intel slice): fast stems, then ONNX stems.
void checkOnnxOnly (const juce::File& song, const juce::File& cache)
{
    Rig rig (cache);
    check (rig.loadSong (song), "song loaded");
    const double at = 0.3 * rig.length();
    rig.seek (at);
    rig.p->requestDeckAiStemsAsync (0);
    const auto l = load();
    const double fast = rig.waitFor ([&] { return rig.fastAt (at); }, 60.0);
    const double onnx = rig.waitFor ([&] { return rig.neuralAt (at, 2); }, 900.0);
    note ("fast stems after " + secs (fast) + ", ONNX stems after a further " + secs (onnx) + " (" + l + ")");
    check (onnx >= 0.0, "with Core ML unavailable, ONNX stems arrive");
    check (! rig.neuralAt (at, 1), "and no Core ML region was published");
}

juce::String secs (double s) { return s < 0 ? juce::String ("never") : juce::String (s, 2) + " s"; }
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    if (argc < 2 || ! juce::File (argv[1]).existsAsFile())
    {
        std::cerr << "usage: StemDeckNativeStems <song.wav, 44.1 kHz, 2 min or longer>\n";
        return 2;
    }
    if (! AppleStemEngine::isCompiledIn())
    {
        // The Intel slice of a universal build (run it with: arch -x86_64), or a build
        // without native stems: ONNX has to do the work.
        std::cout << "no native Core ML engine in this slice -> ONNX" << std::endl;
        const auto cache = juce::File::getSpecialLocation (juce::File::tempDirectory)
                               .getChildFile ("stemdeck-native-stems-" + juce::Uuid().toString());
        check (! stemdeck::nativeStemsSupportedHere() && AppleStemEngine::defaultModelFile() == juce::File(),
               "not supported, and no model is offered");
        checkOnnxOnly (juce::File (argv[1]), cache);
        cache.deleteRecursively();
        std::cout << (failures == 0 ? "ONNX_ONLY_OK" : "ONNX_ONLY_FAILED") << std::endl;
        return failures == 0 ? 0 : 1;
    }
#ifdef STEMDECK_TEST_COREML_MODEL
    if (std::getenv ("SATTARI_STEMDECK_COREML_MODEL") == nullptr)
        setenv ("SATTARI_STEMDECK_COREML_MODEL", STEMDECK_TEST_COREML_MODEL, 1);
#endif
    const juce::File song (argv[1]);
    const auto sandbox = juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("stemdeck-native-stems-" + juce::Uuid().toString());
    sandbox.createDirectory();
    std::cout << "song: " << song.getFileName() << std::endl;

    // ── 1 and 2: time to neural stems, a jump, a hot cue ───────────────────────
    std::cout << "native Core ML, through the processor" << std::endl;
    {
        Rig rig (sandbox.getChildFile ("cache-native"));
        check (rig.loadSong (song), "song loaded");
        const double len = rig.length();
        check (len >= 120.0, "song is 2 min or longer (" + juce::String (len, 1) + " s)");
        const double start = 0.30 * len, cue = 0.85 * len, between = 0.60 * len, jump = 0.45 * len;
        rig.p->setHotCue (0, 0, cue);
        rig.seek (start);
        rig.run (8);   // the 30 Hz refresh hands the cue to the separators

        const double t0 = nowMs();
        rig.p->requestDeckAiStemsAsync (0);
        const auto l0 = load();
        const double fast = rig.waitFor ([&] { return rig.fastAt (start) || rig.neuralAt (start); }, 60.0);
        const double first = rig.waitFor ([&] { return rig.neuralAt (start, 1); }, 300.0);
        note ("from the request (" + l0 + "): stems under the playhead after " + secs (fast < 0 ? -1 : fast)
              + ", Core ML stems under it after " + secs (first < 0 ? -1 : (nowMs() - t0) / 1000.0));
        check (first >= 0.0, "Core ML stems reach the playhead");

        // A jump to a place not separated yet.
        bool jumpCold = ! rig.neuralAt (jump);
        rig.seek (jump);
        const auto l1 = load();
        const double afterJump = rig.waitFor ([&] { return rig.neuralAt (jump, 1); }, 300.0);
        note ("jump to " + juce::String (jump, 0) + " s (" + juce::String (jumpCold ? "not separated yet" : "already separated")
              + ", " + l1 + "): Core ML stems after " + secs (afterJump));
        check (afterJump >= 0.0, "Core ML stems follow a jump");

        // The hot cue's region comes before the song between the playhead and it.
        const double cueReady = rig.waitFor ([&] { return rig.neuralAt (cue, 1); }, 600.0);
        const bool betweenReady = rig.neuralAt (between, 1);
        note ("hot cue at " + juce::String (cue, 0) + " s ready after " + secs (cueReady)
              + "; " + juce::String (between, 0) + " s (between) " + (betweenReady ? "was" : "was not") + " ready then");
        check (cueReady >= 0.0 && ! betweenReady, "the hot cue is separated before the song between the playhead and the cue");

        const double all = rig.waitFor ([&]
        {
            const auto lane = rig.p->deckAt (0).getStemAudio (DeckPlayer::drumsStem);
            return lane != nullptr && lane->progressive == nullptr;
        }, 1200.0);
        note ("whole song separated and the full set loaded after " + secs (all < 0 ? -1 : (nowMs() - t0) / 1000.0)
              + " (" + load() + ")");
        check (all >= 0.0, "the full Core ML set replaces the regions");
    }

    // ── 3: destroyed mid-separation ────────────────────────────────────────────
    std::cout << "teardown mid-separation" << std::endl;
    {
        double destroyMs = -1;
        {
            Rig rig (sandbox.getChildFile ("cache-teardown"));
            check (rig.loadSong (song), "song loaded");
            rig.seek (0.5 * rig.length());
            rig.p->requestDeckAiStemsAsync (0);
            const double first = rig.waitFor ([&] { return rig.neuralAt (0.5 * rig.length(), 1); }, 300.0);
            check (first >= 0.0, "separation is under way (a Core ML region landed)");
            rig.run (20);
            const double t = nowMs();
            rig.p.reset();
            destroyMs = nowMs() - t;
        }
        note ("processor destroyed in " + juce::String (destroyMs, 0) + " ms with the separation running (" + load() + ")");
        check (destroyMs >= 0.0 && destroyMs < 15000.0, "teardown mid-separation returns within 15 s");
        // A second processor separates normally afterwards: nothing was left wedged.
        Rig again (sandbox.getChildFile ("cache-teardown-2"));
        check (again.loadSong (song), "a new processor loads the song");
        again.seek (0.2 * again.length());
        again.p->requestDeckAiStemsAsync (0);
        check (again.waitFor ([&] { return again.neuralAt (0.2 * again.length(), 1); }, 300.0) >= 0.0,
               "a new processor separates with Core ML after the teardown");
    }

    // ── 4: a broken Core ML model falls back to ONNX ───────────────────────────
    std::cout << "broken Core ML model -> ONNX" << std::endl;
    {
        const auto broken = sandbox.getChildFile ("broken.mlmodelc");
        broken.createDirectory();
        broken.getChildFile ("model.mil").replaceWithText ("not a model");
        const auto* previous = std::getenv ("SATTARI_STEMDECK_COREML_MODEL");
        const std::string restore = previous != nullptr ? previous : "";
        setenv ("SATTARI_STEMDECK_COREML_MODEL", broken.getFullPathName().toRawUTF8(), 1);
        {
            Rig rig (sandbox.getChildFile ("cache-fallback"));
            check (rig.loadSong (song), "song loaded");
            const double at = 0.3 * rig.length();
            rig.seek (at);
            rig.p->requestDeckAiStemsAsync (0);
            const auto l = load();
            const double fast = rig.waitFor ([&] { return rig.fastAt (at); }, 60.0);
            note ("fast stems under the playhead after " + secs (fast));
            const double onnx = rig.waitFor ([&] { return rig.neuralAt (at, 2); }, 900.0);
            note ("ONNX stems under the playhead after a further " + secs (onnx) + " (" + l + ")");
            check (onnx >= 0.0, "with Core ML broken, ONNX stems arrive instead");
            check (! rig.neuralAt (at, 1), "and no Core ML region was published");
        }
        if (restore.empty()) unsetenv ("SATTARI_STEMDECK_COREML_MODEL");
        else setenv ("SATTARI_STEMDECK_COREML_MODEL", restore.c_str(), 1);
    }

    // ── 5: Core ML not supported on this Mac (what macOS 13 gets) ──────────────
    // Forces the run-time gate shut with the good model in place. This Mac is 14+,
    // so the OS check itself is not what closes it here.
    std::cout << "Core ML unavailable -> ONNX" << std::endl;
    {
        check (stemdeck::nativeStemsSupportedHere(), "Core ML is supported on this Mac to begin with");
        setenv ("SATTARI_STEMDECK_COREML", "0", 1);
        check (! stemdeck::nativeStemsSupportedHere() && AppleStemEngine::defaultModelFile() == juce::File(),
               "forced off: not supported, and no model is offered");
        {
            AppleStemEngine engine;
            juce::String message;
            check (! engine.prepare (juce::File (std::getenv ("SATTARI_STEMDECK_COREML_MODEL")), message),
                   "the engine refuses to load the model (" + message + ")");
            checkOnnxOnly (song, sandbox.getChildFile ("cache-unavailable"));
        }
        unsetenv ("SATTARI_STEMDECK_COREML");
    }

    sandbox.deleteRecursively();
    std::cout << (failures == 0 ? "NATIVE_STEMS_OK" : "NATIVE_STEMS_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
