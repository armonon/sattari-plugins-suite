#include "PluginProcessor.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
using Processor = SattariAutoPitchAudioProcessor;
int checks = 0, failures = 0;
void expect (bool pass, const std::string& label)
{
    ++checks; failures += !pass;
    std::printf ("%s %s\n", pass ? "PASS" : "FAIL", label.c_str());
}
void set (Processor& p, const char* id, float value)
{
    auto* parameter = p.parameters().getParameter (id);
    if (parameter == nullptr) throw std::runtime_error (std::string ("missing parameter: ") + id);
    parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
}
struct Head : juce::AudioPlayHead
{
    double rate = 48000.0;
    juce::int64 sample = 0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p; p.setTimeInSamples (sample); p.setTimeInSeconds (sample / rate);
        p.setIsPlaying (true); p.setBpm (120.0); p.setPpqPosition (2.0 * sample / rate); return p;
    }
};
void configure (Processor& p, Head& h, double rate)
{
    h.rate = rate; p.setPlayHead (&h); p.setNonRealtime (true);
    set (p, "xposeMode", 1); set (p, "xposeSemis", 0);
    for (const auto* id : { "autoKey", "neuralPitch", "polyphonic", "capturePitchEdits",
                           "usePitchEdits", "graphTimeCorrection", "followSongKey",
                           "followSongMap", "useKeyMap", "midiTarget", "liveMode", "followReference", "referenceDetune",
                           "humanize", "vibrato", "addVibrato", "inputGain", "outputGain" })
        set (p, id, 0);
    set (p, "keyRoot", 0); set (p, "scaleMode", 2); set (p, "amount", 1); set (p, "speed", 1);
    set (p, "doNoHarm", 0); set (p, "enableCorrection", 1);
    p.setRateAndBufferSizeDetails (rate, 1024); p.prepareToPlay (rate, 1024);
    ((juce::AsyncUpdater&) p).handleUpdateNowIfNeeded();
}
struct Render
{
    std::vector<float> samples;
    bool finite = true;
    double energy = 0.0;
    bool stale220 = false;
};
Render feed (Processor& p, Head& h, int frames, double hz,
             const std::vector<int>& partitions = { 512 }, bool watchStale = false)
{
    Render result; result.samples.reserve ((size_t) frames * 2);
    juce::AudioBuffer<float> audio (2, 1024); juce::MidiBuffer midi;
    int part = 0;
    for (int done = 0; done < frames;)
    {
        const int n = std::min (partitions[(size_t) part++ % partitions.size()], frames - done);
        audio.setSize (2, n, false, false, true);
        for (int i = 0; i < n; ++i)
        {
            // Sample-position formula preserves exact input PCM under arbitrary
            // callback partitions. Unequal channels also cover full stereo audio.
            const double phase = juce::MathConstants<double>::twoPi * hz * (h.sample + i) / h.rate;
            audio.setSample (0, i, (float) (.12 * (std::sin (phase) + .22 * std::sin (2 * phase))));
            audio.setSample (1, i, (float) (.09 * (std::sin (phase + .31) + .13 * std::sin (3 * phase))));
        }
        midi.clear(); p.processBlock (audio, midi);
        for (int i = 0; i < n; ++i)
            for (int ch = 0; ch < 2; ++ch)
            {
                const auto value = audio.getSample (ch, i); result.finite &= std::isfinite (value);
                result.energy += (double) value * value; result.samples.push_back (value);
            }
        if (watchStale)
        {
            const auto frame = p.getDebugFrame();
            result.stale220 |= frame.voiced && std::abs (frame.detectedMidi - 57.0) < .35;
        }
        done += n; h.sample += n;
    }
    return result;
}
Render seconds (Processor& p, Head& h, double seconds, double hz,
                const std::vector<int>& partitions = { 512 }, bool watchStale = false)
{
    return feed (p, h, (int) std::lround (seconds * h.rate), hz, partitions, watchStale);
}
double maximumDifference (const Render& a, const Render& b)
{
    if (a.samples.size() != b.samples.size()) return std::numeric_limits<double>::infinity();
    double worst = 0;
    for (size_t i = 0; i < a.samples.size(); ++i)
        worst = std::max (worst, std::abs ((double) a.samples[i] - b.samples[i]));
    return worst;
}
bool nearPitch (const Processor& p, double hz, double cents = 20.0)
{
    const auto d = p.getDebugFrame(); const double midi = 69 + 12 * std::log2 (hz / 440.0);
    return d.voiced && std::isfinite (d.detectedMidi) && std::abs (d.detectedMidi - midi) * 100 <= cents;
}
void resetAtStart (Processor& p, Head& h) { p.reset(); h.sample = 0; }
void finish (Processor& p) { p.setPlayHead (nullptr); p.releaseResources(); }
void audioEquivalence()
{
    for (const double rate : { 44100.0, 48000.0, 96000.0 })
    {
        Processor fast, reference; Head hf, hr;
        configure (fast, hf, rate); configure (reference, hr, rate);
        // Empty pitch edits keep full analysis active without changing any audio
        // setting or applying a note object: an independent in-process reference.
        set (reference, "usePitchEdits", 1);
        expect (reference.getPitchEdits().empty(), "analysis reference contains no pitch edits");
        for (int semis = -12; semis <= 12; ++semis)
        {
            set (fast, "xposeSemis", (float) semis); set (reference, "xposeSemis", (float) semis);
            resetAtStart (fast, hf); resetAtStart (reference, hr);
            const auto a = seconds (fast, hf, .30, 220.7);
            const auto b = seconds (reference, hr, .30, 220.7);
            const auto label = "rate=" + std::to_string ((int) rate) + " semis=" + std::to_string (semis);
            const auto difference = maximumDifference (a, b);
            std::printf ("METRIC %s max_pcm_difference=%.17g latency_fast=%d latency_reference=%d\n",
                         label.c_str(), difference, fast.getLatencySamples(), reference.getLatencySamples());
            expect (a.finite && b.finite && a.energy > .01 && b.energy > .01
                    && difference == 0 && fast.getLatencySamples() == reference.getLatencySamples(),
                    label + " fixed-Transpose PCM exactly matches full-analysis reference");
            expect (! fast.getDebugFrame().voiced && nearPitch (reference, 220.7),
                    label + " fast readout is unvoiced while reference actually detects input");
        }
        // Reset must recover the same first callback/PDC/audio; awkward fragments
        // test the scheduler and warmed analysis-ring clock, not just steady state.
        set (fast, "xposeSemis", -7); resetAtStart (fast, hf);
        const auto a = seconds (fast, hf, .4, 233.3, { 64 }); resetAtStart (fast, hf);
        const auto b = seconds (fast, hf, .4, 233.3, { 1, 63, 127, 17, 512, 95, 256 });
        expect (a.finite && b.finite && maximumDifference (a, b) == 0,
                "reset/fragmented callback PCM equality rate=" + std::to_string ((int) rate));
        finish (fast); finish (reference);
    }
}
void featureFallbacks()
{
    Processor p; Head h; configure (p, h, 48000);
    seconds (p, h, .2, 220.7); expect (! p.getDebugFrame().voiced, "plain Transpose takes analysis-free path");
    // Capture must keep actual tracking and produce editable, voiced note data.
    set (p, "capturePitchEdits", 1); seconds (p, h, .4, 220.7);
    auto edits = p.getPitchEdits();
    expect (nearPitch (p, 220.7) && ! edits.empty(), "capture bypasses elision and records actual voiced notes");
    if (! edits.empty())
    {
        auto note = edits.front(); note.startSec = 0; note.endSec = 10; note.sourceMidi = 57;
        note.targetMidi = 57; note.gainDb = 0; note.formantSemitones = -100;
        expect (p.setPitchEditEntry (note.id, note), "captured graph object can be edited");
        set (p, "capturePitchEdits", 0); set (p, "usePitchEdits", 1); resetAtStart (p, h);
        const auto zero = seconds (p, h, .5, 220.7); note.gainDb = -6;
        expect (p.setPitchEditEntry (note.id, note), "per-object gain edit accepted"); resetAtStart (p, h);
        const auto lower = seconds (p, h, .5, 220.7);
        double e0 = 0, e1 = 0;
        for (size_t i = zero.samples.size() / 2; i < zero.samples.size(); ++i)
        { e0 += (double) zero.samples[i] * zero.samples[i]; e1 += (double) lower.samples[i] * lower.samples[i]; }
        const double db = 10 * std::log10 (e1 / std::max (1e-20, e0));
        std::printf ("METRIC edit_gain_measured_db=%.9g\n", db);
        expect (zero.finite && lower.finite && e0 > .01 && std::abs (db + 6) < .05,
                "usePitchEdits preserves actual post-engine minus6dB object gain");
    }
    set (p, "capturePitchEdits", 0); set (p, "usePitchEdits", 0); p.clearPitchEdits(); resetAtStart (p, h);
    set (p, "autoKey", 1); set (p, "scaleMode", 0);
    for (const double hz : { 261.625565, 329.627557, 391.995436, 523.251131, 391.995436, 329.627557 })
        seconds (p, h, .3, hz);
    const auto origin = p.currentKeyOrigin();
    std::printf ("METRIC autokey root=%d scale=%d confidence=%.9g\n", origin.root, origin.scale, origin.confidence);
    expect (origin.source == Processor::KeyOrigin::Source::AutoKey && origin.confidence > 0
            && nearPitch (p, 329.627557), "AutoKey retains real monophonic evidence while transposing");
    set (p, "autoKey", 0); seconds (p, h, .1, 440);
    expect (! p.getDebugFrame().voiced, "disabling AutoKey returns to honest unvoiced fast readout");
    set (p, "neuralPitch", 1); const auto before = p.neuralPitchDiagnostics();
    seconds (p, h, .45, 220.7); const auto after = p.neuralPitchDiagnostics();
    expect (p.neuralModelPresent() && after.inferred > before.inferred && after.consumed > before.consumed
            && nearPitch (p, 220.7, 35), "neural enabled disables elision and consumes actual model inference");
    set (p, "neuralPitch", 0); resetAtStart (p, h);
    const int baseLatency = p.getLatencySamples();
    set (p, "graphTimeCorrection", 1); ((juce::AsyncUpdater&) p).handleUpdateNowIfNeeded(); resetAtStart (p, h);
    const auto graph = seconds (p, h, 1.0, 220.7);
    expect (nearPitch (p, 220.7) && p.getLatencySamples() == baseLatency + 24000
            && graph.finite && graph.energy > .01, "graph time retains analysis plus500ms reported delay and finite output");
    set (p, "graphTimeCorrection", 0); set (p, "polyphonic", 1); resetAtStart (p, h);
    seconds (p, h, .3, 220.7);
    expect (nearPitch (p, 220.7), "polyphonic flag conservatively disables Transpose analysis elision");
    finish (p);
}
void mapAndShortResume()
{
    Processor p; Head h; configure (p, h, 48000);
    juce::MemoryBlock state; p.getStateInformation (state);
    const auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize());
    if (xml == nullptr) throw std::runtime_error ("state XML missing");
    auto tree = juce::ValueTree::fromXml (*xml); auto map = tree.getChildWithName ("KeyMap");
    map.removeAllChildren (nullptr); map.setProperty ("dur", 4.0, nullptr);
    for (int i = 0; i < 2; ++i)
    {
        juce::ValueTree seg ("Seg"); seg.setProperty ("t", i ? .6 : 0.0, nullptr);
        seg.setProperty ("r", i ? 11 : 6, nullptr); seg.setProperty ("s", i ? 0 : 1, nullptr);
        seg.setProperty ("c", .8, nullptr); map.appendChild (seg, nullptr);
    }
    juce::AudioProcessor::copyXmlToBinary (*tree.createXml(), state);
    p.setStateInformation (state.getData(), (int) state.getSize());
    set (p, "useKeyMap", 1); set (p, "usePitchEdits", 1); resetAtStart (p, h);
    feed (p, h, 28 * 256, 220); // exact detector and128-sample scheduler boundary
    auto mapped = [&] (int root, int scale)
    {
        const auto o = p.currentKeyOrigin();
        return o.source == Processor::KeyOrigin::Source::KeyMap && o.root == root
            && o.scale == scale && std::abs (o.confidence - .8f) < 1e-6f;
    };
    expect (mapped (6, 1), "fixture map owns shared key verdict before elision");
    set (p, "usePitchEdits", 0); feed (p, h, 256, 220);
    expect (mapped (6, 1) && ! p.getDebugFrame().voiced, "map-owned key survives skip entry boundary");
    set (p, "usePitchEdits", 1); feed (p, h, 128, 220);
    expect (mapped (6, 1), "map-owned key survives skip exit before next detector hop");
    set (p, "usePitchEdits", 0); seconds (p, h, .6, 330);
    expect (mapped (11, 0) && ! p.getDebugFrame().voiced && p.getKeyMapPlayheadSec() > .6,
            "map regions and host playhead continue advancing while analysis is skipped");
    set (p, "useKeyMap", 0); set (p, "usePitchEdits", 1); resetAtStart (p, h);
    feed (p, h, 56 * 256, 220); expect (nearPitch (p, 220), "short-elision fixture tracks old220Hz");
    set (p, "usePitchEdits", 0); feed (p, h, 128, 440, { 17, 31, 64 });
    set (p, "usePitchEdits", 1); seconds (p, h, .2, 440, { 31, 127, 64 });
    const auto fresh = seconds (p, h, .1, 440, { 17, 64 }, true);
    expect (fresh.finite && ! fresh.stale220 && nearPitch (p, 440),
            "short elision followed by dependent-feature resume cannot retain old octave after current window fills");
    finish (p);
}
void liveShortTransposeStudio()
{
    for (const double rate : { 44100.0, 48000.0, 96000.0 })
        for (int profile = 1; profile <= 3; ++profile)
        {
            Processor p; Head h; configure (p, h, rate);
            const auto label = "rate=" + std::to_string ((int) rate) + " live_profile=" + std::to_string (profile);
            const int warmFrames = ((int) (rate * .3) / 256) * 256;
            set (p, "usePitchEdits", 1); feed (p, h, warmFrames, 220);
            expect (nearPitch (p, 220), label + " seeds Studio ring with old220Hz");
            set (p, "liveMode", 1); set (p, "extremeLive", profile == 1 ? 1.0f : 0.0f);
            set (p, "liveProfile", profile == 3 ? 1.0f : 0.0f); set (p, "xposeMode", 0);
            feed (p, h, warmFrames, 440, { 17, 127, 64, 511 });
            expect (nearPitch (p, 440), label + " Live tracks current440Hz");
            set (p, "xposeMode", 1); set (p, "usePitchEdits", 0);
            feed (p, h, 128, 440, { 31, 17, 64 });
            expect (! p.getDebugFrame().voiced, label + " one scheduled Transpose quantum takes skip path");
            set (p, "xposeMode", 0); set (p, "liveMode", 0); set (p, "usePitchEdits", 1);
            const auto resumed = feed (p, h, 512, 440, { 1, 63, 127, 17 }, true);
            expect (resumed.finite && ! resumed.stale220 && nearPitch (p, 440),
                    label + " Studio immediately sees ring kept current during Live after128sample Transpose");
            finish (p);
        }
}
void modeExit()
{
    for (int profile = 0; profile < 4; ++profile)
    {
        Processor p; Head h; configure (p, h, 48000);
        set (p, "liveMode", profile ? 1.0f : 0.0f);
        set (p, "extremeLive", profile == 1 ? 1.0f : 0.0f);
        set (p, "liveProfile", profile == 3 ? 1.0f : 0.0f);
        set (p, "usePitchEdits", 1); seconds (p, h, .3, 220.0);
        expect (nearPitch (p, 220.0), "seed old220Hz tracked frame profile=" + std::to_string (profile));
        set (p, "usePitchEdits", 0); seconds (p, h, .3, 440.0, { 1, 127, 64, 511 });
        expect (! p.getDebugFrame().voiced, "skip entry clears old tracked frame profile=" + std::to_string (profile));
        set (p, "xposeMode", 0);
        const auto recovered = seconds (p, h, .2, 440.0, { 64, 127, 31, 512 }, true);
        expect (recovered.finite && ! recovered.stale220 && nearPitch (p, 440.0),
                "mode exit acquires current440Hz without replaying220Hz profile=" + std::to_string (profile));
        set (p, "xposeMode", 1); seconds (p, h, .1, 330.0); p.reset();
        const auto postReset = seconds (p, h, .25, 330.0, { 17, 64, 127, 512 });
        expect (postReset.finite && postReset.energy > .01 && ! p.getDebugFrame().voiced,
                "reset preserves fast-path unvoiced state and finite audio profile=" + std::to_string (profile));
        finish (p);
    }
}
}
int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    try { audioEquivalence(); featureFallbacks(); mapAndShortResume(); liveShortTransposeStudio(); modeExit(); }
    catch (const std::exception& e) { std::fprintf (stderr, "FAIL exception: %s\n", e.what()); return 2; }
    std::printf ("SUMMARY transpose_analysis checks=%d failures=%d\n", checks, failures);
    return failures ? 1 : 0;
}
