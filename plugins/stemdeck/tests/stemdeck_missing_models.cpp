// StemDeckMissingModels: the app with an AI model left out of the copy, as a release made
// with scripts/release_stemdeck.sh --models would be. One case per run, because engines
// and words are read once:
//
//   StemDeckMissingModels all|demucs|beat|key|analysis|stems|nothing [picture.png]
//
// "demucs" keeps the Core ML stems (Apple silicon, macOS 14 or later) and waits for them;
// the others switch Core ML off, as on an Intel Mac or macOS 13.
// The process gets an empty home folder and no demucs command, so copies of the models
// on this Mac cannot hide the missing one. "all" is the control: if it did not show the
// AI results, the other cases would prove nothing.
// Material: a generated 120 BPM song (kick, bass line, chords, a wavering lead). This
// checks behaviour, not quality.

#include "TestPlatform.h"
#include "MainPluginProcessor.h"
#include "MainPluginEditor.h"
#include "ModelAvailability.h"
#include "AppleStemEngine.h"
#include <algorithm>
#include <cstdlib>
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
} // namespace

int main (int argc, char** argv)
{
    const juce::String which = argc > 1 ? argv[1] : "nothing";
    const bool beatOut = which == "beat" || which == "analysis" || which == "nothing";
    const bool keyOut  = which == "key"  || which == "analysis" || which == "nothing";
    const bool stemsOut = which == "stems" || which == "nothing";
    const bool demucsOut = which == "demucs";
    if (! (beatOut || keyOut || stemsOut || demucsOut || which == "all")) { std::cerr << "unknown case\n"; return 2; }

    // Before anything asks for a folder: an empty home, and only the wanted models.
    const auto sandbox = testplatform::shortTempFolder().getChildFile ("stemdeck-missing-" + juce::Uuid().toString());
    sandbox.createDirectory();
    const auto gone = sandbox.getChildFile ("not-there");
    const juce::File models (STEMDECK_TEST_MODELS_DIR);
    auto put = [] (const char* name, const juce::String& value) { testplatform::setEnvironment (name, value); };
    auto model = [&] (const char* name, const char* file, bool out) { put (name, (out ? gone : models.getChildFile (file)).getFullPathName()); };
    put ("CFFIXED_USER_HOME", sandbox.getFullPathName());
    put ("SATTARI_STEMDECK_STEM_CACHE", sandbox.getChildFile ("stems").getFullPathName());
    put ("SATTARI_STEMDECK_SEPARATOR_CMD", "none");
    put ("SATTARI_STEMDECK_COREML", demucsOut ? "1" : "0");
   #ifdef STEMDECK_TEST_COREML_MODEL
    put ("SATTARI_STEMDECK_COREML_MODEL", STEMDECK_TEST_COREML_MODEL);
   #endif
    model ("SATTARI_STEMDECK_NEURAL_MODEL", "neural-model.onnx", stemsOut || demucsOut);
    model ("SATTARI_STEMDECK_BEAT_MODEL", "beat-model.onnx", beatOut);
    model ("SATTARI_STEMDECK_KEY_MODEL", "keynet.onnx", keyOut);

    juce::ScopedJuceInitialiser_GUI gui;
    std::cout << "left out: " << which << std::endl;
    if (! NeuralBeatEngine::isCompiledIn()) { std::cout << "SKIP: built without ONNX\n"; return 77; }
    for (const char* file : { "neural-model.onnx", "beat-model.onnx", "keynet.onnx" })
        if (! models.getChildFile (file).existsAsFile()) { std::cout << "SKIP: no models/" << file << "\n"; return 77; }
    if (demucsOut && ! AppleStemEngine::defaultModelFile().isDirectory()) { std::cout << "SKIP: no Core ML stems here\n"; return 77; }
    const auto song = makeSong (sandbox);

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
        if (ed != nullptr)
        {
            using Page = stemdeck::blocks::BlocksTrackToolsView;
            ed->setSize (1280, 800);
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
            picture ("board");
            if (auto* wave = dynamic_cast<stemdeck::WaveformRegion*> (ed->findChildWithID ("deckA-waveform")))
            {
                auto drawn = [wave] (int s) { const auto& peaks = wave->getStemPeaks (s); return ! peaks.empty() && *std::max_element (peaks.begin(), peaks.end()) > 0.05f; };
                const auto early = wave->getStemPeaks (2);
                check (rig.waitFor ([&] { return drawn (0) && drawn (1) && drawn (2) && drawn (3); }, 20.0), "no stem is drawn as empty");
                picture ("board");
                if (demucsOut)
                {
                    const bool whole = rig.waitFor ([&] { return rig.p->getDeckStemReadiness (0).progress >= 0.999f; }, 400.0);
                    check (whole, "AI stems arrive without Demucs");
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
                if (stemsOut) check (page->statusWords().startsWith (stemdeck::noAiStemsWords()), "and the page says why");
            }
            if (stemsOut)
            {
                rig.p->requestDeckAiStemsAsync (0);   // what the old screens' buttons would do
                check (rig.waitFor ([&] { return rig.p->getDeckStemReadiness (0).hasStemAudio; }, 60.0), "asking anyway still leaves quick stems");
            }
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
    sandbox.deleteRecursively();
    std::cout << (failures == 0 ? "MISSING_MODELS_OK" : "MISSING_MODELS_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
