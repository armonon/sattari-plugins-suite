// Export loudness through the APP's export path (ArrangementMixdownJob).
//
// Material: GENERATED (noise, kicks and a bright tone, written to a WAV here). This
// checks the mechanism: that an export aims at the loudness asked for, holds the
// true-peak ceiling, and does not shift the audio in time although the limiter
// looks ahead. It says nothing about how a real mix sounds after it.
#include <JuceHeader.h>
#include "ArrangementMixdownJob.h"
#include "LoudnessMeter.h"
#include <iostream>
#include <random>

using namespace stemdeck::offline;

namespace
{
constexpr double SR = 48000.0;
int fails = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << "  " << (ok ? "OK  " : "FAIL") << "  " << what << "\n";
    if (! ok) ++fails;
}

juce::AudioBuffer<float> material (double secs, float level)
{
    std::mt19937 rng (11); std::normal_distribution<float> g (0.0f, 1.0f);
    const int n = (int) (SR * secs); juce::AudioBuffer<float> b (2, n);
    float l = 0, r = 0;
    for (int i = 0; i < n; ++i)
    {
        const double t = i / SR, beat = std::fmod (t, 0.5);
        l = 0.97f * l + 0.25f * g (rng); r = 0.97f * r + 0.25f * g (rng);
        const float kick = (float) (1.5 * std::exp (-beat * 16.0) * std::sin (2 * juce::MathConstants<double>::pi * 52.0 * beat));
        const float tone = (float) (0.25 * std::sin (2 * juce::MathConstants<double>::pi * 15000.0 * t));
        b.setSample (0, i, level * (l + kick + tone));
        b.setSample (1, i, level * (r + kick - tone));
    }
    return b;
}

bool writeWav (const juce::File& f, const juce::AudioBuffer<float>& b)
{
    f.deleteFile();
    std::unique_ptr<juce::OutputStream> s = f.createOutputStream();
    if (s == nullptr) return false;
    juce::WavAudioFormat wav;
    auto w = wav.createWriterFor (s, juce::AudioFormatWriterOptions{}.withSampleRate (SR).withNumChannels (2).withBitsPerSample (32)
                                        .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
    return w != nullptr && w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
}

juce::AudioBuffer<float> readWav (const juce::File& f)
{
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
    juce::AudioBuffer<float> b;
    if (r == nullptr) return b;
    b.setSize (2, (int) r->lengthInSamples);
    r->read (&b, 0, b.getNumSamples(), 0, true, true);
    return b;
}

struct Result { juce::AudioBuffer<float> audio; ArrangementMixdownJob::LoudnessReport report; };
Result exportOnce (const juce::File& source, double length, float ceilingDb, double target, const juce::File& out)
{
    MixdownClip clip; clip.file = source; clip.length = length; clip.gain = 1.0f;
    MixdownMasterSettings master; master.limiterCeilingDb = ceilingDb; master.targetLufs = target;
    std::array<float, MidiClipPlayer::numLanes> gains {}; gains.fill (1.0f);
    ArrangementMixdownJob job (out, SR, { clip }, {}, 124.0, gains, master, {});
    Result res;
    job.onLoudness = [&res] (const ArrangementMixdownJob::LoudnessReport& r) { res.report = r; };
    job.runJob();
    juce::MessageManager::getInstance()->runDispatchLoopUntil (200);   // the report arrives on the message thread
    res.audio = readWav (out);
    return res;
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("StemDeckExportLoudness", {}, false);
    dir.createDirectory();
    const double secs = 20.0;

    // 1. Quiet material aimed at -14 LUFS, true peak under -1 dBTP.
    {
        const auto src = dir.getChildFile ("quiet.wav");
        const auto in = material (secs, 0.08f);
        writeWav (src, in);
        const auto before = stemdeck::LoudnessMeter::measure (in, SR);
        const auto r = exportOnce (src, secs, -1.0f, -14.0, dir.getChildFile ("aimed.wav"));
        const auto m = stemdeck::LoudnessMeter::measure (r.audio, SR);
        std::cout << "  info  source " << before.integratedLufs << " LUFS, " << before.truePeakDb << " dBTP\n";
        check (std::abs (m.integratedLufs + 14.0) <= 0.2, "aimed at -14: the file reads " + juce::String (m.integratedLufs, 2) + " LUFS (24-bit file)");
        check (m.truePeakDb <= -1.0 + 0.01, "true peak " + juce::String (m.truePeakDb, 3) + " dBTP under the -1 ceiling");
        check (std::abs (r.report.integratedLufs - m.integratedLufs) <= 0.02, "the job's report (" + juce::String (r.report.integratedLufs, 2) + ") matches the file");
        check (r.report.limiterGuardClips == 0, "the guard clip never acted");
        check (r.audio.getNumSamples() == in.getNumSamples(), "the file is as long as the arrangement (" + juce::String (r.audio.getNumSamples()) + " samples)");
    }
    // 2. Below the ceiling and no target: the export is the source, sample-aligned.
    {
        const auto src = dir.getChildFile ("soft.wav");
        const auto in = material (secs, 0.05f);
        writeWav (src, in);
        const auto r = exportOnce (src, secs, -1.0f, 0.0, dir.getChildFile ("as-is.wav"));
        double worst = 0.0;
        for (int c = 0; c < 2; ++c) for (int i = 0; i < juce::jmin (in.getNumSamples(), r.audio.getNumSamples()); ++i)
            worst = juce::jmax (worst, (double) std::abs (r.audio.getSample (c, i) - in.getSample (c, i)));
        check (worst < 2.0e-7, "untouched below the ceiling and not shifted in time (largest difference "
                               + juce::String (juce::Decibels::gainToDecibels ((float) worst, -200.0f), 1) + " dBFS, 24-bit rounding)");
    }
    // 3. Hot material at its own level: the limiter holds the true peak.
    {
        const auto src = dir.getChildFile ("hot.wav");
        writeWav (src, material (secs, 0.6f));
        const auto r = exportOnce (src, secs, -1.0f, 0.0, dir.getChildFile ("hot-out.wav"));
        const auto m = stemdeck::LoudnessMeter::measure (r.audio, SR);
        check (m.truePeakDb <= -1.0 + 0.01, "hot export: true peak " + juce::String (m.truePeakDb, 3) + " dBTP under the -1 ceiling");
    }
    dir.deleteRecursively();
    std::cout << (fails == 0 ? "EXPORT_LOUDNESS_OK" : "EXPORT_LOUDNESS_FAIL") << "\n";
    return fails == 0 ? 0 : 1;
}
