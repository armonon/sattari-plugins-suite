// A stem rendered alone (a stem print, a row-pitch re-drive) plays at the channel's
// pitch times the stem's, at any tempo, synced or not, driven as StemPrint.cpp drives
// it: one decision and one locked position per block. Generated tones only.
//
// Why it exists: through the granular path a -2 st bass came out at the pitch its
// tempo gave it (0 cents at its own tempo, +41 cents at 128/125), on FMAK songs in
// StemDeckUserFlow, 2026-12-18. Grains restart every ~23 ms, so a low note cannot be
// moved by a few semitones. A stem alone now goes through Rubber Band.
#include "DeckPlayer.h"
#include "BeatSyncEngine.h"
#include "TimePitchEngine.h"

#include <cmath>
#include <iostream>
#include <string>

namespace
{
constexpr double rate = 44100.0;

std::shared_ptr<const DeckPlayer::LoadedAudio> sine (double hz, double seconds)
{
    auto a = std::make_shared<DeckPlayer::LoadedAudio>();
    const int n = (int) (rate * seconds);
    a->audio.setSize (2, n);
    a->sourceSampleRate = rate;
    a->path = "synthetic://stem-pitch.wav";
    for (int i = 0; i < n; ++i)
    {
        const auto v = (float) (0.5 * std::sin (juce::MathConstants<double>::twoPi * hz * i / rate));
        a->audio.setSample (0, i, v); a->audio.setSample (1, i, v);
    }
    return a;
}

double frequency (const juce::AudioBuffer<float>& b, int skip)
{
    const auto* d = b.getReadPointer (0);
    int first = -1, last = -1, count = 0;
    for (int i = skip + 1; i < b.getNumSamples(); ++i)
        if (d[i - 1] <= 0.0f && d[i] > 0.0f)
        {
            const double at = i - 1 + (double) -d[i - 1] / (double) (d[i] - d[i - 1]);
            if (first < 0) first = (int) at;
            last = (int) at; ++count;
        }
    return count > 1 ? (count - 1) * rate / (double) (last - first) : 0.0;
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    struct Case { float tempo, pitchSt; bool keep; float stemSt; bool synced; };
    int failures = 0;
    for (const auto& c : { Case { 1.0f, 0.0f, false, -2.0f, true }, Case { 1.024f, 2.0f, true, -2.0f, true },
                           Case { 0.9376f, 0.0f, true, -2.0f, true }, Case { 1.024f, 2.0f, true, 0.0f, true },
                           Case { 1.024f, 2.0f, true, -2.0f, false }, Case { 0.96f, 2.0f, true, -5.0f, true },
                           Case { 1.0f, 0.0f, false, 3.0f, false } })
    {
        for (const bool alone : { true, false })
        {
            DeckPlayer deck;
            deck.prepare (rate, 512, 2);
            deck.setStemAloneRender (alone);
            const auto clock = std::make_shared<DeckPlayer::LoadedAudio>();
            auto& cl = const_cast<DeckPlayer::LoadedAudio&> (*clock);
            cl.audio.setSize (2, 2); cl.audio.clear(); cl.sourceSampleRate = rate; cl.logicalLengthSamples = (juce::int64) (rate * 8.0);
            deck.setLoadedAudio (clock);
            deck.setStemAudio (DeckPlayer::bassStem, sine (110.0, 8.0));
            std::array<float, DeckPlayer::numStemLanes> gains {}, pitches {};
            gains[(size_t) DeckPlayer::bassStem] = 1.0f;
            pitches[(size_t) DeckPlayer::bassStem] = c.stemSt;
            TimePitchDecision d;
            d.tempoRatio = c.tempo; d.pitchRatio = std::pow (2.0f, c.pitchSt / 12.0f); d.pitchSemitones = c.pitchSt;
            d.sourceRateMultiplier = d.tempoRatio * d.pitchRatio; d.pitchPreservingActive = c.keep;
            juce::AudioBuffer<float> out (2, (int) rate * 4);
            for (int at = 0; at < out.getNumSamples(); at += 512)
            {
                BeatSyncEngine::PlaybackPlan plan;
                plan.syncEnabled = plan.hasLockedSourcePosition = c.synced;
                plan.tempoRatio = c.tempo;
                plan.lockedSourcePositionSamples = 4096.0 + (double) at * c.tempo;
                juce::AudioBuffer<float> block (2, 512); block.clear();
                deck.process (block, 0, 512, true, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, d, gains, pitches, plan);
                for (int ch = 0; ch < 2; ++ch) out.copyFrom (ch, at, block, ch, 0, juce::jmin (512, out.getNumSamples() - at));
            }
            // Key-locked or pitched, the pitch is the channel's times the stem's; plain
            // tape speed (neither) follows the speed.
            const bool locked = c.keep || c.stemSt != 0.0f;
            const double want = 110.0 * (locked ? std::pow (2.0, (c.pitchSt + c.stemSt) / 12.0) : (double) d.sourceRateMultiplier);
            const double heard = frequency (out, (int) rate);
            const double cents = heard > 0.0 ? 1200.0 * std::log2 (heard / want) : 9999.0;
            std::cout << (alone ? "alone " : "live  ") << "tempo " << c.tempo << " pitch " << c.pitchSt << " key lock " << c.keep
                      << " stem " << c.stemSt << " synced " << c.synced << ": " << heard << " Hz, want " << want << " (" << cents << " cents)";
            if (alone && std::abs (cents) > 10.0) { std::cout << "  FAIL"; ++failures; }
            std::cout << std::endl;
        }
    }
    // Timing: a click every 0.5 s of source, played synced; where do the clicks land
    // against the locked source position? Key-locked (Rubber Band) and straight.
    {
        auto clicks = std::make_shared<DeckPlayer::LoadedAudio>();
        clicks->audio.setSize (2, (int) (rate * 20.0)); clicks->audio.clear(); clicks->sourceSampleRate = rate;
        for (int i = (int) (rate * 0.25); i < clicks->audio.getNumSamples(); i += (int) (rate * 0.5))
            for (int k = 0; k < 64; ++k) for (int ch = 0; ch < 2; ++ch) clicks->audio.setSample (ch, i + k, 0.9f * (1.0f - k / 64.0f));
        struct T { float tempo, pitchSt; bool keep; };
        for (const auto& c : { T { 1.0f, 0.0f, false }, T { 1.024f, 2.0f, true }, T { 1.024f, 0.0f, true }, T { 1.024f, 0.0f, false }, T { 0.9376f, 0.0f, true } })
        {
            DeckPlayer deck;
            deck.prepare (rate, 512, 2);
            deck.setLoadedAudio (clicks);
            std::array<float, DeckPlayer::numStemLanes> gains {}, pitches {};
            gains[(size_t) DeckPlayer::fullMixStem] = 1.0f;
            TimePitchDecision d;
            d.tempoRatio = c.tempo; d.pitchRatio = std::pow (2.0f, c.pitchSt / 12.0f); d.pitchSemitones = c.pitchSt;
            d.sourceRateMultiplier = d.tempoRatio * d.pitchRatio; d.pitchPreservingActive = c.keep;
            juce::AudioBuffer<float> out (2, (int) rate * 8);
            const double start = rate * 2.0;
            for (int at = 0; at < out.getNumSamples(); at += 512)
            {
                BeatSyncEngine::PlaybackPlan plan;
                plan.syncEnabled = plan.hasLockedSourcePosition = true;
                plan.tempoRatio = c.tempo;
                plan.lockedSourcePositionSamples = start + (double) at * c.tempo;
                juce::AudioBuffer<float> block (2, 512); block.clear();
                deck.process (block, 0, 512, true, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, d, gains, pitches, plan);
                for (int ch = 0; ch < 2; ++ch) out.copyFrom (ch, at, block, ch, 0, juce::jmin (512, out.getNumSamples() - at));
            }
            // Expected output time of source click s: (s - start) / tempo.
            double sum = 0.0; int n = 0;
            const auto* x = out.getReadPointer (0);
            for (int i = (int) rate * 2; i < out.getNumSamples() - 1; ++i)
                if (std::abs (x[i]) > 0.3f && std::abs (x[i - 1]) <= 0.3f)
                {
                    // nearest source click
                    const double src = start + i * c.tempo;
                    const double k = std::round ((src - rate * 0.25) / (rate * 0.5));
                    const double expect = (rate * 0.25 + k * rate * 0.5 - start) / c.tempo;
                    sum += (i - expect) / rate * 1000.0; ++n;
                    i += (int) (rate * 0.2);
                }
            std::cout << "timing: tempo " << c.tempo << " pitch " << c.pitchSt << " key lock " << c.keep << ": clicks land "
                      << (n > 0 ? sum / n : 0.0) << " ms after the locked position (" << n << " clicks)" << std::endl;
        }
    }
    std::cout << (failures == 0 ? "StemDeck stem pitch contract ok" : "StemDeck stem pitch contract FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
