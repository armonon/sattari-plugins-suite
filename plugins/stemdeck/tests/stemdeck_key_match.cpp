// Key matching contract (KeyMatch.h and everything that reads it).
//
//   A. MATHS     — exhaustive over all 24 x 24 key pairs: Same Key lands on the
//                  target's Camelot number in the track's own mode; Harmonic
//                  always lands compatible and never moves more than 2 st;
//                  relative major/minor need no shift. The legacy tonic-only
//                  path is reproduced bit for bit (old sessions replay as they
//                  sounded) — and is shown to be the mode-blind one.
//   B. RENDER    — on the real TrackDeckBody path, a 440 Hz track tagged A minor
//                  comes out at the pitch the maths promises; a match forces
//                  pitch-preserving playback even with Key Lock off (same tempo);
//                  and against a C major project key the new path leaves it at
//                  440 Hz where the legacy path transposed it to 523 Hz.
//   C. PROCESSOR — one-tap match with no project key adopts the reference
//                  channel's key, the shift the processor reports equals the
//                  maths, and every write is captured as an event.
//
// SYNTHETIC SIGNALS. Part B uses a sine with a hand-set key tag so the test is
// about matching, not detection. Part C uses generated triads and accepts
// WHATEVER key the detector reports — it checks the matching contract around
// that key, not detection accuracy (which is uncertified on real music).
//
//   StemDeckKeyMatch -> prints KEYMATCH_OK on success
#include "MainPluginProcessor.h"
#include "TrackDeckBody.h"
#include "KeyMatch.h"
#include <cmath>
#include <iostream>
#include <vector>

using namespace stemdeck::keymatch;

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}

// ── Part A ───────────────────────────────────────────────────────────────────
void partA()
{
    std::cout << "A. key matching maths (all 24 x 24 pairs)" << std::endl;
    const Key cMaj { 0, false }, aMin { 9, true }, gMaj { 7, false }, eMin { 4, true }, fsMaj { 6, false };
    check (camelotLabel (cMaj) == "8B" && camelotLabel (aMin) == "8A"
               && camelotLabel (gMaj) == "9B" && camelotLabel (eMin) == "9A" && camelotLabel (fsMaj) == "2B",
           "Camelot labels: C=8B, Am=8A, G=9B, Em=9A, F#=2B");
    check (shiftFor (aMin, cMaj, Mode::sameKey) == 0 && shiftFor (aMin, cMaj, Mode::harmonic) == 0,
           "A minor against C major needs no shift (relative keys share every note)");
    check (effectiveShift (aMin, { 0, 1, false, 0 }) == 3,
           "the legacy tonic-only path moves A minor +3 against C - the mode-blind bug, kept only for replay");
    check (shiftFor (aMin, cMaj, Mode::off) == 0 && shiftFor ({}, cMaj, Mode::harmonic) == 0
               && shiftFor (aMin, {}, Mode::harmonic) == 0,
           "off, an unknown track key, or no project key -> no shift");
    check (shiftFor (cMaj, fsMaj, Mode::sameKey) == -6, "a tritone resolves downward (-6, not +6)");

    bool sameOk = true, harmOk = true, harmMinimal = true, legacyOk = true;
    int harmMax = 0, sameMax = 0;
    for (int t = 0; t < 24; ++t)
        for (int g = 0; g < 24; ++g)
        {
            const Key track { t % 12, t >= 12 }, target { g % 12, g >= 12 };
            const int s = shiftFor (track, target, Mode::sameKey);
            const auto sameLanded = transposed (track, s);
            sameOk = sameOk && camelotNumber (sameLanded) == camelotNumber (target) && sameLanded.minor == track.minor;
            sameMax = std::max (sameMax, std::abs (s));

            const int h = shiftFor (track, target, Mode::harmonic);
            harmOk = harmOk && compatible (transposed (track, h), target);
            harmMax = std::max (harmMax, std::abs (h));
            for (int alt = -6; alt <= 6; ++alt)   // nothing compatible is cheaper
                if (compatible (transposed (track, alt), target) && std::abs (alt) < std::abs (h))
                    harmMinimal = false;

            for (int choice = 0; choice <= 12; ++choice)
            {
                const int legacy = effectiveShift (track, { 0, 0, false, choice });
                const int expected = choice == 0 ? 0 : TrackAnalyzer::nearestSemitoneDelta (track.pc, choice - 1);
                legacyOk = legacyOk && legacy == expected;
            }
        }
    check (sameOk, "Same Key always lands on the target's Camelot number, in the track's own mode");
    check (sameMax <= 6, "Same Key never moves more than 6 st (max " + juce::String (sameMax) + ")");
    check (harmOk, "Harmonic always lands on a compatible key (same number or +/-1)");
    check (harmMax <= 2, "Harmonic never moves more than 2 st (max " + juce::String (harmMax) + ")");
    check (harmMinimal, "Harmonic picks the cheapest compatible shift");
    check (legacyOk, "legacy KeyTarget path equals TrackAnalyzer::nearestSemitoneDelta for every pair");
}

// ── Part B ───────────────────────────────────────────────────────────────────
constexpr double kRate = 44100.0;

double toneLevel (const std::vector<float>& x, double hz)
{
    const double w = juce::MathConstants<double>::twoPi * hz / kRate, coeff = 2.0 * std::cos (w);
    double s1 = 0.0, s2 = 0.0;
    for (float v : x) { const double s0 = v + coeff * s1 - s2; s2 = s1; s1 = s0; }
    return std::sqrt (std::max (0.0, s1 * s1 + s2 * s2 - coeff * s1 * s2)) * 2.0 / (double) x.size();
}

struct RenderResult { double at440, atExpected, playheadRatio; };

RenderResult renderTagged (int keyMatch, int masterKey, bool masterMinor, double expectedHz)
{
    constexpr int block = 512, chans = 2;
    auto a = std::make_shared<DeckPlayer::LoadedAudio>();
    const int n = (int) (kRate * 6.0);
    a->audio.setSize (2, n);
    a->sourceSampleRate = kRate;
    a->path = "synthetic://key-match-440.wav";
    a->displayName = "440 Hz tagged A minor";
    for (int i = 0; i < n; ++i)
    {
        const float v = (float) (0.4 * std::sin (juce::MathConstants<double>::twoPi * 440.0 * i / kRate));
        a->audio.setSample (0, i, v); a->audio.setSample (1, i, v);
    }
    a->analysis = TrackAnalyzer::analyze (a->audio, kRate);
    a->analysis.keyPitchClass = 9;      // hand-set: this part tests MATCHING, not detection
    a->analysis.keyIsMinor = true;
    a->analysis.keyConfidence = 0.9f;
    a->analysis.keyLowConfidence = false;

    TrackDeckBody body;
    body.prepare (kRate, block, chans);
    body.deckPlayer().setLoadedAudio (a);
    body.params.play = true; body.params.volume = 0.0f; body.params.fader = 1.0f;
    body.params.beatSync = false;
    body.params.keyLock = false;        // the match itself must engage pitch preservation
    body.params.keyMatch = keyMatch;
    body.params.masterKey = masterKey;
    body.params.masterKeyMinor = masterMinor;

    BlockContext ctx; juce::MidiBuffer midi;
    ctx.numSamples = block; ctx.leftBusGain = ctx.rightBusGain = 1.0f; ctx.midi = &midi; ctx.transport.bpm = 120.0;
    juce::AudioBuffer<float> scratch (chans, block);
    std::vector<float> tail;
    const int blocks = (int) (3.0 * kRate / block);
    double headAtMeasureStart = 0.0;
    for (int b = 0; b < blocks; ++b)
    {
        if (b == blocks / 2) headAtMeasureStart = body.deckPlayer().getPlayheadReferenceSamples();
        scratch.clear();
        body.processInto (scratch, ctx);
        if (b >= blocks / 2)
            for (int i = 0; i < block; ++i) tail.push_back (scratch.getSample (0, i));
    }
    const double advanced = body.deckPlayer().getPlayheadReferenceSamples() - headAtMeasureStart;
    return { toneLevel (tail, 440.0), toneLevel (tail, expectedHz), advanced / (double) tail.size() };
}

void partB()
{
    std::cout << "B. render path (440 Hz tagged A minor, Key Lock OFF)" << std::endl;
    const double bFlat = 440.0 * std::pow (2.0, 2.0 / 12.0);    // +2 st

    // Same Key against B minor: A minor -> B minor = +2 st.
    const auto up = renderTagged ((int) Mode::sameKey, 12, true, bFlat);
    std::cout << "       same key -> Bm: 440 Hz " << up.at440 << "  493.9 Hz " << up.atExpected
              << "  playhead rate " << up.playheadRatio << std::endl;
    check (up.atExpected > 4.0 * up.at440, "matched to B minor the track sounds 2 st up (493.9 Hz dominates 440 Hz)");
    check (std::abs (up.playheadRatio - 1.0) < 0.02,
           "the match engaged pitch preservation: tempo unchanged with Key Lock off");

    // Harmonic against C major: relative key, so no shift.
    const auto rel = renderTagged ((int) Mode::harmonic, 1, false, 440.0 * std::pow (2.0, 3.0 / 12.0));
    std::cout << "       harmonic -> C: 440 Hz " << rel.at440 << "  523.3 Hz " << rel.atExpected << std::endl;
    check (rel.at440 > 4.0 * rel.atExpected, "matched to C major (its relative) the track stays at 440 Hz");

    // Legacy path, same project key, match off: the old +3 st transpose.
    const auto legacy = renderTagged ((int) Mode::off, 1, false, 440.0 * std::pow (2.0, 3.0 / 12.0));
    std::cout << "       legacy  -> C: 440 Hz " << legacy.at440 << "  523.3 Hz " << legacy.atExpected << std::endl;
    check (legacy.atExpected > 4.0 * legacy.at440,
           "with match off the legacy tonic path still transposes +3 st (replay compatibility)");
}

// ── Part C ───────────────────────────────────────────────────────────────────
juce::File makeTriad (const char* name, std::array<double, 3> hz)
{
    auto f = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile (name);
    const int sr = 44100, n = sr * 12;
    juce::AudioBuffer<float> buf (2, n);
    for (int i = 0; i < n; ++i)
    {
        // Pulsed chord + kick at 120 BPM: the analyzer rejects an onset-free
        // drone outright (no grid -> no analysis at all), so give it a rhythm.
        const double t = (double) i / sr;
        const double beatPhase = std::fmod (t * 2.0, 1.0);
        const double chordEnv = 0.55 + 0.45 * std::exp (-beatPhase * 6.0);
        float v = (float) (0.45 * std::exp (-beatPhase * 18.0)
                           * std::sin (juce::MathConstants<double>::twoPi * 55.0 * t));
        for (double f0 : hz) v += (float) (0.14 * chordEnv * std::sin (juce::MathConstants<double>::twoPi * f0 * t));
        buf.setSample (0, i, v); buf.setSample (1, i, v);
    }
    f.deleteFile();
    juce::WavAudioFormat wav;
    if (std::unique_ptr<juce::OutputStream> os = f.createOutputStream())
        if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}
                                                  .withSampleRate (sr).withNumChannels (2).withBitsPerSample (16)))
            w->writeFromAudioSampleBuffer (buf, 0, n);
    return f;
}

void waitForKey (MainPluginProcessor& p, int deck)
{
    const double deadline = juce::Time::getMillisecondCounterHiRes() + 20000.0;
    while ((p.deckAt (deck).getRefinedAnalysis() == nullptr || ! p.getDeckTrackKey (deck).valid())
           && juce::Time::getMillisecondCounterHiRes() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
}

void partC()
{
    std::cout << "C. processor: one-tap match + capture" << std::endl;
    const auto t0 = makeTriad ("stemdeck-keymatch-a.wav", { 220.0, 261.63, 329.63 });   // A C E
    const auto t1 = makeTriad ("stemdeck-keymatch-b.wav", { 246.94, 311.13, 369.99 }); // B D# F#

    MainPluginProcessor proc;
    proc.prepareToPlay (44100.0, 512);
    proc.loadDeckFileAsync (0, t0);
    proc.loadDeckFileAsync (1, t1);
    waitForKey (proc, 0);
    waitForKey (proc, 1);
    for (int d = 0; d < 2; ++d)
    {
        const auto a = proc.getDeckActiveAnalysis (d);
        std::cout << "       deck " << d << ": loaded=" << (proc.deckAt (d).getLoadedAudio() != nullptr)
                  << " refined=" << (proc.deckAt (d).getRefinedAnalysis() != nullptr)
                  << " pc=" << a.keyPitchClass << " minor=" << a.keyIsMinor << " conf=" << a.keyConfidence
                  << " bpm=" << a.detectedBpm << std::endl;
    }
    const auto k0 = proc.getDeckTrackKey (0), k1 = proc.getDeckTrackKey (1);
    std::cout << "       detected: deck A " << keyName (k0) << " " << camelotLabel (k0)
              << ", deck B " << keyName (k1) << " " << camelotLabel (k1) << std::endl;
    check (k0.valid() && k1.valid(), "both generated triads produced a key to match against");
    if (! k0.valid() || ! k1.valid()) return;

    check (! proc.getProjectKey().valid(), "a new project has no project key");
    // A fresh directory per run: the recorder never overwrites, and a take
    // writes sibling -mic / -send-return files beside the main one.
    const auto takeDir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getNonexistentChildFile ("stemdeck-keymatch-take", "", false);
    takeDir.createDirectory();
    const auto takeFile = takeDir.getChildFile ("take.wav");
    check (proc.beginMasterRecording (takeFile), "intent capture started");

    juce::AudioBuffer<float> buf (2, 512); juce::MidiBuffer midi;
    for (int b = 0; b < 4; ++b) { buf.clear(); proc.processBlock (buf, midi); }

    check (proc.engageDeckKeyMatch (1, 0), "one-tap match on deck B succeeds");
    for (int i = 0; i < 20; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
    for (int b = 0; b < 4; ++b) { buf.clear(); proc.processBlock (buf, midi); }

    check (proc.getProjectKey() == k0, "with no project key, the match adopted deck A's key (incl. mode)");
    check (proc.getDeckKeyMatchMode (1) == Mode::harmonic, "deck B is in Harmonic match");
    const int expected = shiftFor (k1, k0, Mode::harmonic);
    check (proc.getDeckKeyMatchShift (1) == expected,
           "the shift the processor reports equals the maths (" + juce::String (expected) + " st)");
    check (compatible (transposed (k1, proc.getDeckKeyMatchShift (1)), k0), "deck B now lands compatible with deck A");
    check (proc.getDeckKeyMatchShift (0) == 0, "deck A (no match engaged) is untouched");

    const auto stream = proc.dispatcher().takeRecorded();
    proc.stopMasterRecording();
    takeDir.deleteRecursively();
    bool sawMode = false, sawKey = false, sawMinor = false;
    for (const auto& e : stream)
        if (e.type == stemdeck::events::EventType::param)
        {
            sawMode  = sawMode  || e.param.id == stemdeck::events::ParamId::keyMatchMode;
            sawKey   = sawKey   || e.param.id == stemdeck::events::ParamId::masterKey;
            sawMinor = sawMinor || e.param.id == stemdeck::events::ParamId::masterKeyMinor;
        }
    check (sawMode,  "the match mode change was captured as an event");
    check (sawKey,   "the adopted project key was captured as an event");
    check (sawMinor || ! k0.minor, "the project key's mode was captured (or is the default, major)");

    proc.setDeckKeyMatchMode (1, Mode::off);
    check (proc.getDeckKeyMatchShift (1) == effectiveShift (k1, { 0, k0.pc + 1, k0.minor, 0 }),
           "turning match off falls back to the legacy path, nothing else");
    t0.deleteFile(); t1.deleteFile();
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    std::cout << "StemDeck key matching contract (synthetic material)" << std::endl;
    partA();
    partB();
    partC();
    if (failures != 0) { std::cout << "KEYMATCH_FAILED (" << failures << ")" << std::endl; return 1; }
    std::cout << "KEYMATCH_OK" << std::endl;
    return 0;
}
