// StemDeckMissingModels: the app with an AI model left out of the copy, as a release made
// with scripts/release_stemdeck.sh --models would be. One case per run, because engines
// and words are read once:
//
//   StemDeckMissingModels <left out> [picture.png]
//
// <left out> is "none" or a comma list of demucs, scnet, beat, key. Add "old" to run as
// an Intel Mac or macOS 13 would, where the Core ML stems (scnet) cannot run.
// The release choices in docs/release/MODEL-LICENCES.md, each on a new and an old Mac:
//   a  none | old                      b  demucs | old,demucs
//   c  demucs,key | old,demucs,key     d  demucs,scnet,beat,key | old,demucs,scnet,beat,key
// "busy" makes the Core ML model unreadable for the first 1.2 s, as a busy Mac can: the AI
// stems must still arrive (one failed read used to switch them off until a restart).
// "locked" keeps it unreadable until the app has given up, then makes it readable: the next
// separation must use it again, without a restart.
// "bundled" (the app) and "plugin" (a VST3) are a fresh Mac: the test copies itself into a
// bundle with the models in Contents/Resources, as the release script ships them, and runs
// there with an empty home and no model named. Every model must be found in the bundle,
// and the AI results must show.
// "fingerprint" runs alone: the same model files always give the same fingerprint, while
// other threads work. Until 2026-12-17 a file name was read after it was freed, and about
// one fingerprint in some thousand was wrong. That is too rare to fail here every time.
// The process gets an empty home folder and no demucs command, so copies of the models
// on this Mac cannot hide the missing one. "none" is the control: if it did not show the
// AI results, the other cases would prove nothing.
// Material: a generated 120 BPM song (kick, bass line, chords, a wavering lead). This
// checks behaviour, not quality.

#include "TestPlatform.h"
#include "MainPluginProcessor.h"
#include "MainPluginEditor.h"
#include "ModelAvailability.h"
#include "AppleStemEngine.h"
#include "StemProvider.h"
#include "NeuralStemEngine.h"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <set>
#include <sys/stat.h>
#include <thread>
#include <spawn.h>
#include <sys/clonefile.h>
#include <sys/wait.h>
extern char** environ;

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

// The app falls back quietly when the Core ML stems fail, so watch what it logs.
struct Log : juce::Logger
{
    void logMessage (const juce::String& m) override
    {
        const juce::ScopedLock l (lock);
        std::cout << m << std::endl;
        if (m.contains ("stems unavailable")) gaveUp = true;
    }
    juce::CriticalSection lock;
    std::atomic<bool> gaveUp { false };
};

constexpr double kRate = 44100.0;
constexpr int kBlock = 512;

juce::File makeSong (const juce::File& dir)
{
    const int n = (int) (40.0 * kRate);
    juce::AudioBuffer<float> b (2, n);
    juce::Random rng (42);
    const double tau = juce::MathConstants<double>::twoPi;
    double bass = 0, lead = 0;
    constexpr double roots[] { 65.41, 87.31, 98.0, 65.41 };   // C F G C, one bar each
    for (int i = 0; i < n; ++i)
    {
        const double t = i / kRate, inBeat = std::fmod (t, 0.5), inHalf = std::fmod (t + 0.25, 0.5);
        const double root = roots[(int) (t / 2.0) % 4];
        const double kick = std::exp (-inBeat * 18.0) * std::sin (tau * (50.0 * inBeat + 8.0 * (1.0 - std::exp (-inBeat * 30.0))));
        const double hat = inHalf < 0.04 ? (rng.nextDouble() * 2.0 - 1.0) * std::exp (-inHalf * 90.0) : 0.0;
        bass += root / kRate;
        const double chord = std::sin (tau * root * 4 * t) + std::sin (tau * root * 5 * t) + std::sin (tau * root * 6 * t);
        lead += (root * 8.0 * (1.0 + 0.01 * std::sin (tau * 5.5 * t))) / kRate;
        const double middle = 0.3 * kick + 0.2 * std::sin (tau * bass) + 0.12 * std::sin (tau * lead), side = 0.05 * chord;
        b.setSample (0, i, (float) (middle + side + 0.15 * hat));
        b.setSample (1, i, (float) (middle - side + 0.15 * hat));
    }
    const auto file = dir.getChildFile ("song.wav");
    std::unique_ptr<juce::FileOutputStream> out (file.createOutputStream());
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (out.get(), kRate, 2, 24, {}, 0));
    if (writer == nullptr) return {};
    out.release();
    writer->writeFromAudioSampleBuffer (b, 0, n);
    return file;
}

struct Rig
{
    Rig() : p (std::make_unique<MainPluginProcessor>()) { p->prepareToPlay (kRate, kBlock); }
    void param (const char* id, float plain)
    {
        auto* q = p->parameters().getParameter (id);
        q->setValueNotifyingHost (q->convertTo0to1 (plain));
    }
    bool load (const juce::File& song)
    {
        p->loadDeckFileAsync (0, song, true);
        for (int i = 0; i < 1500 && p->deckAt (0).getLoadedAudio() == nullptr; ++i) { pump (20); run (1); }
        return p->deckAt (0).getLoadedAudio() != nullptr;
    }
    juce::AudioBuffer<float> run (int blocks)
    {
        juce::AudioBuffer<float> all (2, blocks * kBlock), audio (2, kBlock);
        juce::MidiBuffer midi;
        for (int b = 0; b < blocks; ++b)
        {
            audio.clear();
            p->processBlock (audio, midi);
            for (int c = 0; c < 2; ++c) all.copyFrom (c, b * kBlock, audio, c, 0, kBlock);
        }
        p->serviceDeferredActions();
        return all;
    }
    // Two seconds from 8 s in, after a moment for the switches to settle.
    juce::AudioBuffer<float> listen()
    {
        param ("deckAPlay", 0.0f); run (4);
        p->seekDeckSeconds (0, 8.0); run (4); pump (50);
        param ("deckAPlay", 1.0f); run (40);
        return run (172);
    }
    template <class Done> bool waitFor (Done done, double seconds)
    {
        const auto end = juce::Time::getMillisecondCounterHiRes() + seconds * 1000.0;
        while (juce::Time::getMillisecondCounterHiRes() < end) { if (done()) return true; pump (20); run (1); }
        return done();
    }
    std::unique_ptr<MainPluginProcessor> p;
};

double rmsDb (const juce::AudioBuffer<float>& b)
{
    return juce::Decibels::gainToDecibels (juce::jmax (b.getRMSLevel (0, 0, b.getNumSamples()), b.getRMSLevel (1, 0, b.getNumSamples())), -200.0f);
}
double differenceDb (juce::AudioBuffer<float> a, const juce::AudioBuffer<float>& b)
{
    for (int c = 0; c < 2; ++c) a.addFrom (c, 0, b, c, 0, a.getNumSamples(), -1.0f);
    return rmsDb (a);
}
// Every visible word a user can read or hover over, on components (not painted text).
void gatherWords (juce::Component& c, std::set<juce::String>& words)
{
    if (! c.isVisible() || c.getBounds().isEmpty()) return;
    if (auto* b = dynamic_cast<juce::Button*> (&c)) words.insert (b->getButtonText());
    if (auto* l = dynamic_cast<juce::Label*> (&c)) words.insert (l->getText());
    if (auto* t = dynamic_cast<juce::TooltipClient*> (&c)) words.insert (t->getTooltip());
    if (auto* box = dynamic_cast<juce::ComboBox*> (&c))
        for (int i = 0; i < box->getNumItems(); ++i) words.insert (box->getItemText (i));
    words.insert (c.getTitle()); words.insert (c.getDescription()); words.insert (c.getHelpText());
    for (auto* child : c.getChildren()) gatherWords (*child, words);
}
bool namesAi (const juce::String& s)
{
    const auto tokens = juce::StringArray::fromTokens (s, " .,:;/()-", "");
    return tokens.contains ("AI") || s.containsIgnoreCase ("neural") || s.containsIgnoreCase ("demucs") || s.containsIgnoreCase ("separat");
}
// The fingerprint is part of the stem cache key, so it may never change for the same files.
void fingerprintsAgree()
{
    const auto dir = juce::File ("/private/tmp").getChildFile ("stemdeck-fingerprint-" + juce::Uuid().toString());
    dir.createDirectory();
    for (int i = 0; i < 60; ++i) dir.getChildFile ("part-" + juce::String::repeatedString ("x", i)).replaceWithText ("weights");
    std::atomic<bool> stop { false };
    std::vector<std::thread> others;   // they reuse freed text as soon as it is freed
    for (int k = 0; k < 24; ++k)
        others.emplace_back ([&] { while (! stop) for (int n = 1; n < 40; ++n) juce::String s (juce::String::repeatedString ("#", n)); });
    const auto first = StemProvider::modelFingerprint (dir);
    int wrong = 0;
    for (int i = 0; i < 1000; ++i) if (StemProvider::modelFingerprint (dir) != first) ++wrong;
    stop = true;
    for (auto& t : others) t.join();
    check (first.isNotEmpty() && wrong == 0, "the same files give the same fingerprint: " + juce::String (wrong) + " of 1000 differ");
    dir.getChildFile ("part-x").replaceWithText ("weightz");
    check (StemProvider::modelFingerprint (dir) != first, "control: a changed file changes it");
   #ifdef STEMDECK_TEST_COREML_MODEL
    if (const auto given = juce::SystemStats::getEnvironmentVariable ("EXPECT_MODEL_FINGERPRINT", {}); given.isNotEmpty())
        check (StemProvider::modelFingerprint (juce::File (STEMDECK_TEST_COREML_MODEL)).startsWith (given), "stems made before 2026-12-17 stay valid");
   #endif
    dir.deleteRecursively();
}
// Copies (clones) this test program into a bundle with the shipped models and runs it there.
int runInsideBundle (const juce::String& which, const char* extension)
{
    const auto sandbox = juce::File ("/private/tmp").getChildFile ("stemdeck-bundled-" + juce::Uuid().toString());
    const auto contents = sandbox.getChildFile (juce::String ("Sattari Songboard") + extension).getChildFile ("Contents");
    const auto exe = contents.getChildFile ("MacOS").getChildFile ("Sattari Songboard");
    const auto resources = contents.getChildFile ("Resources");
    exe.getParentDirectory().createDirectory();
    resources.createDirectory();
    sandbox.getChildFile ("home").createDirectory();
    auto clone = [] (const juce::File& from, const juce::File& to)
    { return ::clonefile (from.getFullPathName().toRawUTF8(), to.getFullPathName().toRawUTF8(), 0) == 0; };
    bool copied = clone (juce::File::getSpecialLocation (juce::File::currentExecutableFile), exe);
    const juce::File models (STEMDECK_TEST_MODELS_DIR);
    for (const char* file : { "neural-model.onnx", "beat-model.onnx", "keynet.onnx" })
        copied = copied && clone (models.getChildFile (file), resources.getChildFile (file));
   #ifdef STEMDECK_TEST_COREML_MODEL
    copied = copied && clone (juce::File (STEMDECK_TEST_COREML_MODEL), resources.getChildFile ("scnet_coreml.mlmodelc"));
   #endif
    contents.getChildFile ("Info.plist").replaceWithText (
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict>"
        "<key>CFBundleExecutable</key><string>Sattari Songboard</string>"
        "<key>CFBundleIdentifier</key><string>com.sattari.test.bundled-models</string>"
        "<key>CFBundlePackageType</key><string>APPL</string></dict></plist>\n");
    check (copied, "the test bundle is made");
    if (! copied) { sandbox.deleteRecursively(); return 1; }
    for (const char* name : { "SATTARI_STEMDECK_NEURAL_MODEL", "SATTARI_STEMDECK_BEAT_MODEL",
                              "SATTARI_STEMDECK_KEY_MODEL", "SATTARI_STEMDECK_COREML_MODEL" })
        unsetenv (name);
    const auto home = sandbox.getChildFile ("home").getFullPathName();
    setenv ("HOME", home.toRawUTF8(), 1);
    setenv ("CFFIXED_USER_HOME", home.toRawUTF8(), 1);
    setenv ("STEMDECK_INSIDE_TEST_BUNDLE", "1", 1);
    const auto path = exe.getFullPathName().toStdString();
    const auto arg = which.toStdString();
    char* args[] { const_cast<char*> (path.c_str()), const_cast<char*> (arg.c_str()), nullptr };
    pid_t child = 0;
    int status = 1;
    if (posix_spawn (&child, path.c_str(), nullptr, nullptr, args, environ) == 0)
        waitpid (child, &status, 0);
    sandbox.deleteRecursively();
    return WIFEXITED (status) ? WEXITSTATUS (status) : 1;
}
} // namespace

int main (int argc, char** argv)
{
    const juce::String which = argc > 1 ? argv[1] : "none";
    if (which == "fingerprint")
    {
        fingerprintsAgree();
        std::cout << (failures == 0 ? "MISSING_MODELS_OK" : "MISSING_MODELS_FAILED") << std::endl;
        return failures == 0 ? 0 : 1;
    }
    const auto list = juce::StringArray::fromTokens (which, ",", "");
    for (const auto& word : list)
        if (! juce::StringArray { "none", "old", "busy", "locked", "bundled", "plugin", "demucs", "scnet", "beat", "key" }.contains (word)) { std::cerr << "unknown case\n"; return 2; }
    const bool inBundle = std::getenv ("STEMDECK_INSIDE_TEST_BUNDLE") != nullptr;
    if ((list.contains ("bundled") || list.contains ("plugin")) && ! inBundle)
    {
        juce::ScopedJuceInitialiser_GUI init;
        return runInsideBundle (which, list.contains ("plugin") ? ".vst3" : ".app");
    }
    const bool beatOut = list.contains ("beat"), keyOut = list.contains ("key"), demucsOut = list.contains ("demucs");
    const bool scnetOut = list.contains ("scnet"), oldMac = list.contains ("old");
    const bool coreMl = ! scnetOut && ! oldMac;          // stems from the Core ML model
    const bool stemsOut = demucsOut && ! coreMl;         // no AI stems at all

    // Before anything asks for a folder: an empty home, and only the wanted models.
    const auto sandbox = testplatform::shortTempFolder().getChildFile ("stemdeck-missing-" + juce::Uuid().toString());
    sandbox.createDirectory();
    const auto gone = sandbox.getChildFile ("not-there");
    const juce::File models (STEMDECK_TEST_MODELS_DIR);
    auto put = [] (const char* name, const juce::String& value) { testplatform::setEnvironment (name, value); };
    auto model = [&] (const char* name, const char* file, bool out) { put (name, (out ? gone : models.getChildFile (file)).getFullPathName()); };
    if (! inBundle) put ("CFFIXED_USER_HOME", sandbox.getFullPathName());
    put ("SATTARI_STEMDECK_STEM_CACHE", sandbox.getChildFile ("stems").getFullPathName());
    put ("SATTARI_STEMDECK_SEPARATOR_CMD", "none");
    put ("SATTARI_STEMDECK_COREML", oldMac ? "0" : "1");
    if (! inBundle)
    {
       #ifdef STEMDECK_TEST_COREML_MODEL
        put ("SATTARI_STEMDECK_COREML_MODEL", scnetOut ? gone.getFullPathName() : juce::String (STEMDECK_TEST_COREML_MODEL));
       #endif
        model ("SATTARI_STEMDECK_NEURAL_MODEL", "neural-model.onnx", demucsOut);
        model ("SATTARI_STEMDECK_BEAT_MODEL", "beat-model.onnx", beatOut);
        model ("SATTARI_STEMDECK_KEY_MODEL", "keynet.onnx", keyOut);
    }

    juce::ScopedJuceInitialiser_GUI gui;
    static Log log;
    juce::Logger::setCurrentLogger (&log);
    std::cout << "left out: " << which << std::endl;
    if (! NeuralBeatEngine::isCompiledIn()) { std::cout << "SKIP: built without ONNX\n"; return 77; }
    for (const char* file : { "neural-model.onnx", "beat-model.onnx", "keynet.onnx" })
        if (! models.getChildFile (file).existsAsFile()) { std::cout << "SKIP: no models/" << file << "\n"; return 77; }
    if (coreMl && ! AppleStemEngine::defaultModelFile().isDirectory()) { std::cout << "SKIP: no Core ML stems here\n"; return 77; }
    if (inBundle)
    {
        const auto resources = juce::File::getSpecialLocation (juce::File::currentApplicationFile).getChildFile ("Contents/Resources");
        const auto home = juce::File ("~").getFullPathName();
        note ("running in " + juce::File::getSpecialLocation (juce::File::currentApplicationFile).getFileName() + ", home " + home);
        check (home.contains ("stemdeck-bundled-"), "the home folder is the empty one");
        auto inside = [&] (const juce::File& f, const char* what)
        { check (f.isAChildOf (resources), juce::String (what) + " is found in the bundle: " + f.getFullPathName()); };
        inside (NeuralBeatEngine::defaultModelFile(), "the beat model");
        inside (NeuralKeyEngine::defaultModelFile(), "the key model");
        inside (NeuralStemEngine::defaultModelFile(), "the Demucs model");
        inside (AppleStemEngine::defaultModelFile(), "the Core ML stem model");
        check (stemdeck::missingAnalysisWords().isEmpty(), "the app names no model as missing");
    }
    const auto song = makeSong (sandbox);
    std::thread unblock;
    const bool locked = list.contains ("locked");
    if (locked || list.contains ("busy"))
    {
        const auto copy = sandbox.getChildFile ("scnet_coreml.mlmodelc");
        AppleStemEngine::defaultModelFile().copyDirectoryTo (copy);
        put ("SATTARI_STEMDECK_COREML_MODEL", copy.getFullPathName());
        const auto path = copy.getChildFile ("metadata.json").getFullPathName().toStdString();
        check (::chmod (path.c_str(), 0) == 0, "the model cannot be read at first");
        if (! locked) unblock = std::thread ([path] { juce::Thread::sleep (1200); ::chmod (path.c_str(), 0644); });
        else
        {
            Rig rig;
            check (rig.load (song), "the song loads and is playable");
            check (rig.waitFor ([&] { return log.gaveUp.load(); }, 120.0), "the app gives the Core ML stems up for this song");
            check (rig.waitFor ([&] { return ! rig.p->getDeckStemReadiness (0).working; }, 300.0), "and finishes without them");
            check (rig.p->getDeckStemReadiness (0).canPrepare, "Get stems still works");
            ::chmod (path.c_str(), 0644);
            rig.p->requestDeckAiStemsAsync (0);
            check (rig.waitFor ([&] { return rig.p->getDeckStemReadiness (0).progress >= 0.999f; }, 400.0), "the next try gets AI stems, with no restart");
        }
    }
    if (locked)
    {
        juce::Logger::setCurrentLogger (nullptr);
        sandbox.deleteRecursively();
        std::cout << (failures == 0 ? "MISSING_MODELS_OK" : "MISSING_MODELS_FAILED") << std::endl;
        return failures == 0 ? 0 : 1;
    }

    {   // ── Beats, tempo and key ──────────────────────────────────────────────
        Rig rig;
        check (rig.load (song), "the song loads and is playable");
        const bool done = rig.waitFor ([&] { return ! rig.p->deckAt (0).isAnalysisRefining() && rig.p->getDeckAnalysis (0).detectedBpm > 0.0f; }, 240.0);
        check (done, "the analysis finishes");
        const auto a = rig.p->getDeckAnalysis (0);
        note ("tempo " + juce::String (a.detectedBpm, 2) + " from " + (a.beatSource == TrackAnalysis::Source::neural ? "AI" : "basic")
              + ", key " + a.keyName() + " from " + (a.keySource == TrackAnalysis::Source::neural ? "AI" : "basic"));
        check (std::abs (a.detectedBpm - 120.0f) < 1.0f, "the tempo is right (120)");
        if (beatOut) check (a.beatSource == TrackAnalysis::Source::dsp && ! a.tempoDisputed(), "no tempo is credited to the missing model, and none is marked doubtful");
        else         check (a.beatSource == TrackAnalysis::Source::neural, "control: the beat model is used when present");
        if (keyOut)  check (a.keySource == TrackAnalysis::Source::dsp, "no key is credited to the missing model");
        if (inBundle) check (a.keySource == TrackAnalysis::Source::neural, "the key comes from the AI model");
        check (a.hasKey(), "there is a key");
        check (stemdeck::missingAnalysisWords().isEmpty() == ! (beatOut || keyOut), "words about the analysis: \"" + stemdeck::missingAnalysisWords() + "\"");

        // ── Stems ─────────────────────────────────────────────────────────────
        const auto ready = rig.p->getDeckStemReadiness (0);
        check (ready.canPrepare == ! stemsOut, stemsOut ? "the app knows it cannot make AI stems" : "AI stems are on offer");
        if (stemsOut)
        {
            check (rig.waitFor ([&] { return rig.p->getDeckStemReadiness (0).hasStemAudio; }, 60.0), "quick stems arrive");
            const auto later = rig.waitFor ([&] { return ! rig.p->getDeckStemReadiness (0).working; }, 20.0);
            check (later, "nothing claims to be working on stems");
            rig.waitFor ([] { return false; }, 2.0);
            check (rig.p->getDeckStemReadiness (0).hasStemAudio, "and the quick stems stay");

            const auto full = rig.listen();
            note ("everything on: " + juce::String (rmsDb (full), 1) + " dB");
            check (rmsDb (full) > -40.0, "the song sounds");
            static constexpr const char* names[] { "drums", "bass", "music", "vocals" };
            for (int s = 0; s < 4; ++s)
            {
                rig.p->setStemMutedDispatched (0, s, true);
                const auto cut = rig.listen();
                const double left = rmsDb (cut), moved = differenceDb (full, cut);
                check (left > -50.0 && moved > -60.0, juce::String (names[s]) + " off: " + juce::String (left, 1)
                       + " dB left, " + juce::String (moved, 1) + " dB taken out");
                rig.p->setStemMutedDispatched (0, s, false);
            }
            for (int s = 0; s < 4; ++s)      // each stem alone is not empty
            {
                for (int k = 0; k < 4; ++k) rig.p->setStemMutedDispatched (0, k, k != s);
                const auto alone = rig.listen();
                check (rmsDb (alone) > -60.0, juce::String (names[s]) + " alone: " + juce::String (rmsDb (alone), 1) + " dB");
            }
            for (int k = 0; k < 4; ++k) rig.p->setStemMutedDispatched (0, k, false);
        }

        // ── What the screen says ──────────────────────────────────────────────
        std::unique_ptr<juce::AudioProcessorEditor> editor (rig.p->createEditor());
        auto* ed = dynamic_cast<MainPluginEditor*> (editor.get());
        check (ed != nullptr, "the window opens");
        auto picture = [&] (const char* tag)
        {
            pump (600);
            if (argc < 3) return;
            const juce::File base (juce::File::getCurrentWorkingDirectory().getChildFile (argv[2]));
            const auto file = base.getSiblingFile (base.getFileNameWithoutExtension() + "-" + tag + ".png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            juce::PNGImageFormat().writeImageToStream (ed->createComponentSnapshot (ed->getLocalBounds()), out);
        };
        if (ed != nullptr)
        {
            using Page = stemdeck::blocks::BlocksTrackToolsView;
            ed->setSize (1280, 800);
            picture ("board");
            if (auto* wave = dynamic_cast<stemdeck::WaveformRegion*> (ed->findChildWithID ("deckA-waveform")))
            {
                auto drawn = [wave] (int s) { const auto& peaks = wave->getStemPeaks (s); return ! peaks.empty() && *std::max_element (peaks.begin(), peaks.end()) > 0.05f; };
                const auto early = wave->getStemPeaks (2);
                check (rig.waitFor ([&] { return drawn (0) && drawn (1) && drawn (2) && drawn (3); }, 20.0), "no stem is drawn as empty");
                picture ("board");
                if (coreMl)
                {
                    const bool whole = rig.waitFor ([&] { return rig.p->getDeckStemReadiness (0).progress >= 0.999f; }, 400.0);
                    check (whole, "AI stems arrive from the Core ML model");
                    check (rig.waitFor ([&] { return wave->getStemPeaks (2) != early && wave->getStemPeaks (2) != wave->getStemPeaks (1); }, 30.0),
                           "each block then shows its own stem");
                    picture ("board-finished");
                }
            }
            else check (false, "the waveform exists");
            ed->showChannelTools (0);
            picture ("channel");
            auto* page = dynamic_cast<Page*> (ed->findChildWithID ("blocks-track-tools"));
            check (page != nullptr && page->isVisible(), "the channel tools open");
            if (page != nullptr)
            {
                note ("the page says: \"" + page->statusWords() + "\"");
                check (page->act (Page::getStems).isEnabled() == ! stemsOut, stemsOut ? "Get stems is greyed out" : "Get stems works");
                if (stemsOut)
                {
                    check (page->statusWords().startsWith (stemdeck::noAiStemsWords()), "and the page says why");
                    check (stemdeck::noAiStemsWords().contains ("macOS 14") == ! scnetOut, "a newer Mac is suggested only if it would help");
                }
            }
            if (stemsOut)
            {
                rig.p->requestDeckAiStemsAsync (0);   // what the old screens' buttons would do
                check (rig.waitFor ([&] { return rig.p->getDeckStemReadiness (0).hasStemAudio; }, 60.0), "asking anyway still leaves quick stems");
            }
        }
        if (ed != nullptr)
        {   // ── No screen may promise a model that is not here ────────────────
            using S = MainPluginEditor::PrimarySurface;
            std::set<juce::String> words;
            auto visit = [&] (const char* tag) { pump (400); gatherWords (*ed, words); picture (tag); };
            for (const auto& [surface, tag] : { std::pair { S::perform, "perform" }, { S::library, "library" }, { S::mixer, "mixer" },
                                                { S::arranger, "arrange" }, { S::session, "session" }, { S::files, "files" } })
            { ed->selectPrimarySurface (surface); visit (tag); }
            ed->showChannelDetail (0); visit ("detail");
            ed->selectPrimarySurface (S::perform);
            if (auto* tools = ed->findChildWithID ("blocks-tools"))
            {
                ed->setMasterDetailVisible (true, false);
                visit ("master");
                ed->setMasterDetailVisible (true, true);
                visit ("tools");
                check (tools->isVisible(), "the Tools page opens");
                const auto foot = dynamic_cast<stemdeck::blocks::BlocksToolsView*> (tools)->statusWords();
                note ("Tools says: \"" + foot + "\"");
                check ((foot == stemdeck::missingAnalysisWords()) == (beatOut || keyOut), "Tools names a missing beat or key model, and only then");
            }
            for (const auto& w : words) if (namesAi (w)) note ("on screen: \"" + w + "\"");
            if (stemsOut && beatOut && keyOut)
                for (const auto& w : words)
                    if (namesAi (w)) check (w.contains (stemdeck::noAiStemsWords()) || w == stemdeck::missingAnalysisWords(), "honest: \"" + w + "\"");
        }
        editor.reset();
    }

    {   // ── Closed straight after a load, with whatever is there still starting ──
        Rig rig;
        rig.p->loadDeckFileAsync (0, song, true);
        pump (30);
        const double t = juce::Time::getMillisecondCounterHiRes();
        rig.p.reset();
        const double ms = juce::Time::getMillisecondCounterHiRes() - t;
        check (ms < 15000.0, "closing right after a load takes " + juce::String (ms, 0) + " ms");
    }
    if (unblock.joinable()) unblock.join();
    if (coreMl) check (! log.gaveUp, "the Core ML stems were never given up");
    juce::Logger::setCurrentLogger (nullptr);
    sandbox.deleteRecursively();
    std::cout << (failures == 0 ? "MISSING_MODELS_OK" : "MISSING_MODELS_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
