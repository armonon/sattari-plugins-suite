// A channel's own take files keep what the channel played, peaks over 0 dBFS included.
//
// THE BUG THIS PINS (found 2026-12-19 on FMAK 112315 -> 112369, StemDeckDemoCheck).
// A channel is recorded before its fader (take-deck-X-source.wav) and after it
// (take-deck-X.wav). Before the master limiter a channel can run over 0 dBFS: a hot
// master, trim, EQ, the time stretcher's overshoot. The take files were 24-bit WAV,
// which clips at full scale, so the recording held a clipped channel. Live the float
// signal reached the limiter whole; the export from intent plays the recording, so it
// played the clipped one: B alone came out 0.22 dB louder than the live master with
// -27.8 dB left over (the live limiter acted, the export's never did), and the export
// failed the demo check. Now those files are 32-bit float.
//
// Generated material: a 20 s noise-and-tone track peaking at 0.9, the channel's gain
// at its top (x3), the fader at 0.2, so before the fader the channel peaks near 2.7
// while the master stays under the limiter's ceiling (so the limiter is idle and the
// master is the channel recording times the fader, sample for sample).
#include "MainPluginProcessor.h"
#include <iostream>

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
constexpr double kRate = 48000.0;
constexpr int kBlock = 512;

juce::AudioBuffer<float> readAll (const juce::File& f)
{
    juce::AudioFormatManager m; m.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (m.createReaderFor (f));
    juce::AudioBuffer<float> b;
    if (r == nullptr) return b;
    b.setSize ((int) r->numChannels, (int) r->lengthInSamples);
    r->read (&b, 0, (int) r->lengthInSamples, 0, true, true);
    return b;
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juce;
    std::cout << "--- StemDeck hot channel take" << std::endl;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("stemdeck-hot-take", {}, false);
    dir.createDirectory();
    {
        MainPluginProcessor p;
        p.setPlayConfigDetails (2, 2, kRate, kBlock);
        p.prepareToPlay (kRate, kBlock);
        const auto wav = dir.getChildFile ("hot-track.wav");
        {
            const int len = (int) (kRate * 20);
            juce::AudioBuffer<float> b (2, len);
            juce::Random rng (7);
            for (int i = 0; i < len; ++i)
                for (int c = 0; c < 2; ++c)
                    b.setSample (c, i, 0.45f * std::sin ((float) (2.0 * juce::MathConstants<double>::pi * (110.0 + 55.0 * c) * i / kRate))
                                       + 0.45f * (2.0f * rng.nextFloat() - 1.0f));
            std::unique_ptr<juce::OutputStream> os (wav.createOutputStream());
            juce::WavAudioFormat fmt;
            auto w = fmt.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (kRate).withNumChannels (2).withBitsPerSample (24));
            check (w != nullptr && w->writeFromAudioSampleBuffer (b, 0, len), "a generated track is written");
        }
        p.loadDeckFileAsync (0, wav, {});
        for (int i = 0; i < 500 && p.getDeckPath (0) != wav.getFullPathName(); ++i)
            juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
        check (p.getDeckPath (0) == wav.getFullPathName(), "the track is loaded");
        auto set01 = [&p] (const juce::String& id, float normalised)
        { if (auto* q = p.parameters().getParameter (id)) q->setValueNotifyingHost (normalised); };
        auto set = [&p] (const juce::String& id, float v)
        { if (auto* q = p.parameters().getParameter (id)) q->setValueNotifyingHost (q->convertTo0to1 (v)); };
        set ("beatSync", 0.0f); set ("hostSync", 0.0f); set ("deckAKeyLock", 0.0f); set ("deckASync", 0.0f);
        set01 ("deckAVolume", 1.0f);   // the channel's gain at its top
        set ("deckAFader", 0.2f);
        set ("deckAPlay", 1.0f);

        juce::AudioBuffer<float> buf (2, kBlock);
        juce::MidiBuffer midi;
        for (int b = 0; b < 40; ++b) { buf.clear(); p.processBlock (buf, midi); }   // settle the gain ramps
        const auto take = dir.getChildFile ("take.wav");
        check (p.beginMasterRecording (take), "the take starts");
        p.setNonRealtime (true);
        for (int b = 0; b < (int) (6.0 * kRate / kBlock); ++b) { buf.clear(); midi.clear(); p.processBlock (buf, midi); }
        p.setNonRealtime (false);
        p.stopMasterRecording();

        const auto master = readAll (take);
        const auto source = readAll (take.getSiblingFile ("take-deck-A-source.wav"));
        const auto printed = readAll (take.getSiblingFile ("take-deck-A.wav"));
        check (master.getNumSamples() > 0 && source.getNumSamples() > 0 && printed.getNumSamples() > 0, "the take files read back");
        if (failures == 0)
        {
            const float srcPeak = juce::jmax (source.getMagnitude (0, 0, source.getNumSamples()), source.getMagnitude (1, 0, source.getNumSamples()));
            const float masterPeak = juce::jmax (master.getMagnitude (0, 0, master.getNumSamples()), master.getMagnitude (1, 0, master.getNumSamples()));
            std::cout << "  ..   channel before the fader peaks at " << juce::String (juce::Decibels::gainToDecibels (srcPeak), 2)
                      << " dBFS, the master at " << juce::String (juce::Decibels::gainToDecibels (masterPeak), 2) << " dBFS" << std::endl;
            check (srcPeak > 1.5f, "the channel recording keeps its peaks over 0 dBFS (a 24-bit file clips them at 1.0)");
            check (masterPeak < 0.85f, "the master stays under the limiter's ceiling, so the limiter is idle");
            // The master against the recording times one gain, every sample from 1 s in.
            const int from = (int) kRate, to = juce::jmin (master.getNumSamples(), source.getNumSamples(), printed.getNumSamples()) - 2000;
            auto leftOver = [&] (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& ref, double& gainOut)
            {
                double ab = 0.0, bb = 1.0e-30, aa = 1.0e-30;
                for (int c = 0; c < 2; ++c) for (int i = from; i < to; ++i)
                { const double x = a.getSample (c, i), y = ref.getSample (c, i); ab += x * y; bb += y * y; aa += x * x; }
                gainOut = ab / bb;
                double e = 0.0;
                for (int c = 0; c < 2; ++c) for (int i = from; i < to; ++i)
                { const double d = a.getSample (c, i) - gainOut * ref.getSample (c, i); e += d * d; }
                return 10.0 * std::log10 (e / aa + 1.0e-30);
            };
            double g1 = 0.0, g2 = 0.0;
            const double sourceLeft = leftOver (master, source, g1);
            const double printedLeft = leftOver (master, printed, g2);
            std::cout << "  ..   master against the recording before the fader: gain " << juce::String (juce::Decibels::gainToDecibels ((float) g1), 3)
                      << " dB, " << juce::String (sourceLeft, 1) << " dB left over; after the fader: gain "
                      << juce::String (juce::Decibels::gainToDecibels ((float) g2), 3) << " dB, " << juce::String (printedLeft, 1) << " dB left over" << std::endl;
            check (sourceLeft < -100.0, "the master is the recording before the fader times the fader, sample for sample");
            check (printedLeft < -100.0 && std::abs (g2 - 1.0) < 1.0e-4, "the master is the recording after the fader, sample for sample");
        }
    }
    dir.deleteRecursively();
    std::cout << (failures == 0 ? "HOT_CHANNEL_TAKE_OK" : "HOT_CHANNEL_TAKE_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
