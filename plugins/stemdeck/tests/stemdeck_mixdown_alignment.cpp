// A clip whose source is in the same time as the timeline (a channel's own recording
// in an export, or a stem print: both are in take time) must come out of the mixdown
// sample for sample, wherever the clip starts. Until 2026-12-18 the job rounded the
// clip's start to a whole output sample but read the source from the unrounded start,
// so a clip starting between two samples was played up to half a sample late or early
// through the sinc reader: -30 to -50 dB away from the recording on real songs (FMAK
// 112315 -> 112369, demo check, limiter idle), which the master limiter then turned
// into a 0.22 dB level error.
//
// Material: generated noise. Checks the arithmetic, not a sound.
#include "ArrangementMixdownJob.h"
#include <iostream>
#include <string>
#include <cmath>

using namespace stemdeck::offline;

namespace
{
constexpr double SR = 48000.0;
int fails = 0;

void check (bool ok, const std::string& what)
{
    std::cout << (ok ? "  OK    " : "  FAIL  ") << what << std::endl;
    if (! ok) ++fails;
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

juce::AudioBuffer<float> exportClip (const MixdownClip& clip, const juce::File& out)
{
    MixdownMasterSettings master;
    master.limiterCeilingDb = 0.0f;     // the material stays well under it: the limiter passes it untouched
    std::array<float, MidiClipPlayer::numLanes> gains {}; gains.fill (1.0f);
    ArrangementMixdownJob job (out, SR, { clip }, {}, 124.0, gains, master, {});
    job.runJob();
    return readWav (out);
}

// Output sample T against source sample T - shift, over [from, to): dB left over.
double leftOver (const juce::AudioBuffer<float>& out, const juce::AudioBuffer<float>& src, int from, int to, int shift)
{
    double e = 0.0, p = 1.0e-30;
    for (int c = 0; c < 2; ++c)
        for (int t = from; t < to; ++t)
        {
            const double x = src.getSample (c, t - shift), y = t < out.getNumSamples() ? out.getSample (c, t) : 0.0;
            e += (y - x) * (y - x); p += x * x;
        }
    return 10.0 * std::log10 (e / p + 1.0e-30);
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juce;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getNonexistentChildFile ("StemDeckMixdownAlignment", {}, false);
    dir.createDirectory();
    const auto source = dir.getChildFile ("recording.wav");
    juce::AudioBuffer<float> noise (2, (int) (3.0 * SR));
    juce::Random rng (1234);
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < noise.getNumSamples(); ++i) noise.setSample (c, i, 0.2f * (rng.nextFloat() * 2.0f - 1.0f));
    if (! writeWav (source, noise)) { std::cout << "  FAIL  could not write the source WAV" << std::endl; return 1; }
    const auto src = readWav (source);     // as the job will read it (24 bits)

    struct Case { const char* what; double timeline, sourceStart; int shift; };
    for (const auto& k : { Case { "on a sample (0.5 s)", 0.5, 0.5, 0 },
                           Case { "between samples (0.3333 s, 15998.4 samples)", 0.3333, 0.3333, 0 },
                           Case { "between samples (1.00001 s, 48000.48 samples)", 1.00001, 1.00001, 0 },
                           Case { "moved by whole samples (source 0.25 s at 0.5 s)", 0.5, 0.25, 12000 } })
    {
        MixdownClip clip;
        clip.file = source;
        clip.timelineStart = k.timeline;
        clip.sourceStart = k.sourceStart;
        clip.length = 1.0;
        clip.gain = 1.0f;
        const auto out = exportClip (clip, dir.getChildFile ("out.wav"));
        const int from = (int) std::ceil (k.timeline * SR) + 64, to = (int) (k.timeline * SR) + (int) (0.9 * SR);
        const double db = out.getNumSamples() > to ? leftOver (out, src, from, to, k.shift) : 0.0;
        check (db < -120.0, std::string ("a clip ") + k.what + " plays its source sample for sample: "
                                + juce::String (db, 1).toStdString() + " dB left over");
    }
    dir.deleteRecursively();
    std::cout << (fails == 0 ? "MIXDOWN_ALIGNMENT_OK" : "MIXDOWN_ALIGNMENT_FAIL " + std::to_string (fails)) << std::endl;
    return fails == 0 ? 0 : 1;
}
