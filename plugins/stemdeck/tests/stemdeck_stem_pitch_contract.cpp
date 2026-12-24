// A stem rendered alone (a stem print, a row-pitch re-drive) plays at the channel's
// pitch times the stem's, at any tempo, synced or not, driven as StemPrint.cpp drives
// it: one decision and one locked position per block. Generated tones only.
//
// Why it exists: through the granular path a -2 st bass came out at the pitch its
// tempo gave it (0 cents at its own tempo, +41 cents at 128/125), on FMAK songs in
// StemDeckUserFlow, 2026-12-18. Grains restart every ~23 ms, so a low note cannot be
// moved by a few semitones. A stem alone now goes through Rubber Band.
//
// Live (2026-12-19): a pitched stem plays beside unpitched ones, each pitched stem
// through its own Rubber Band stretcher (DeckPlayer::setCoherentStemPitch). Graded here
// on a 110 Hz bass pitched beside a 660 Hz music stem that is not, each on its own
// spectral peak, and on clicks in a pitched stem landing where the lock says. With the
// old granular path (setCoherentStemPitch (false), what an old take replays) the bass
// is 41-229 cents off and this fails.
#include "DeckPlayer.h"
#include "BeatSyncEngine.h"
#include "TimePitchEngine.h"

#include <algorithm>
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

// The strongest frequency between lo and hi Hz, from a 3 s Hann window after `skip`,
// interpolated between FFT bins (0.17 Hz apart): about 1 cent at 110 Hz.
double peak (const juce::AudioBuffer<float>& b, int skip, double lo, double hi)
{
    constexpr int order = 17, n = 1 << order;
    juce::dsp::FFT fft (order);
    std::vector<float> x ((size_t) (2 * n), 0.0f);
    const int count = juce::jmin (n, b.getNumSamples() - skip);
    for (int i = 0; i < count; ++i)
        x[(size_t) i] = b.getSample (0, skip + i) * (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / (count - 1)));
    fft.performFrequencyOnlyForwardTransform (x.data());
    const int k0 = (int) (lo * n / rate), k1 = (int) (hi * n / rate);
    int at = k0;
    for (int k = k0; k <= k1; ++k) if (x[(size_t) k] > x[(size_t) at]) at = k;
    const double a = std::log (x[(size_t) at - 1] + 1.0e-12), m = std::log (x[(size_t) at] + 1.0e-12), c = std::log (x[(size_t) at + 1] + 1.0e-12);
    const double shift = 0.5 * (a - c) / (a - 2.0 * m + c);
    return (at + shift) * rate / n;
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

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    // "granular": the path before 2026-12-19, for seeing the old figures.
    const bool coherent = ! (argc > 1 && std::string (argv[1]) == "granular");
    // "load": time per block on this machine, against the time a block lasts. Printed, not
    // graded: it depends on the machine and on what else runs.
    if (argc > 1 && std::string (argv[1]) == "load")
    {
        for (const int size : { 128, 512 })
            for (int pitched = -1; pitched <= 4; ++pitched)   // -1: key lock alone
            {
                std::vector<double> least;
                for (int repeat = 0; repeat < 4; ++repeat)
                {
                DeckPlayer deck; deck.prepare (rate, size, 2);
                const auto clock = std::make_shared<DeckPlayer::LoadedAudio>();
                auto& cl = const_cast<DeckPlayer::LoadedAudio&> (*clock);
                cl.audio.setSize (2, 2); cl.audio.clear(); cl.sourceSampleRate = rate; cl.logicalLengthSamples = (juce::int64) (rate * 30.0);
                deck.setLoadedAudio (clock);
                std::array<float, DeckPlayer::numStemLanes> gains {}, pitches {};
                const int lanes[] { DeckPlayer::bassStem, DeckPlayer::drumsStem, DeckPlayer::musicStem, DeckPlayer::vocalsStem };
                for (int i = 0; i < 4; ++i)
                {
                    deck.setStemAudio (lanes[i], sine (110.0 * (i + 1), 30.0)); gains[(size_t) lanes[i]] = 0.5f;
                    if (i < pitched) pitches[(size_t) lanes[i]] = -2.0f;
                }
                TimePitchDecision d; d.tempoRatio = 1.024f; d.pitchRatio = 1.0f; d.sourceRateMultiplier = 1.024f; d.pitchPreservingActive = pitched != 0;
                std::vector<double> us;
                for (int at = 0; at < (int) (rate * 25.0); at += size)
                {
                    BeatSyncEngine::PlaybackPlan plan; plan.syncEnabled = plan.hasLockedSourcePosition = true; plan.tempoRatio = 1.024f;
                    plan.lockedSourcePositionSamples = 4096.0 + at * 1.024;
                    juce::AudioBuffer<float> block (2, size); block.clear();
                    const auto t0 = juce::Time::getHighResolutionTicks();
                    deck.process (block, 0, size, true, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, d, gains, pitches, plan);
                    us.push_back (juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0) * 1.0e6);
                }
                if (least.empty()) least = us;
                for (size_t k = 0; k < us.size(); ++k) least[k] = std::min (least[k], us[k]);
                }
                // The least of four passes is each block's own work; what is over it is the
                // machine doing something else.
                auto& us = least;
                std::sort (us.begin(), us.end());
                double sum = 0.0; for (double u : us) sum += u;
                const double lasts = size / rate * 1.0e6;
                std::cout << size << " samples, " << (pitched < 0 ? "key lock alone  " : pitched == 0 ? "tape speed      " : (std::to_string (pitched) + " stem(s) pitched"))
                          << ": mean " << 100.0 * sum / (double) us.size() / lasts << "% of a block, 99.9% of blocks under "
                          << 100.0 * us[(size_t) ((double) us.size() * 0.999)] / lasts << "%, worst " << 100.0 * us.back() / lasts << "%" << std::endl;
            }
        return 0;
    }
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
            deck.setCoherentStemPitch (coherent);
            const auto clock = std::make_shared<DeckPlayer::LoadedAudio>();
            auto& cl = const_cast<DeckPlayer::LoadedAudio&> (*clock);
            cl.audio.setSize (2, 2); cl.audio.clear(); cl.sourceSampleRate = rate; cl.logicalLengthSamples = (juce::int64) (rate * 8.0);
            deck.setLoadedAudio (clock);
            deck.setStemAudio (DeckPlayer::bassStem, sine (110.0, 8.0));
            std::array<float, DeckPlayer::numStemLanes> gains {}, pitches {};
            gains[(size_t) DeckPlayer::bassStem] = 1.0f;
            // Live, the music stem plays beside the bass, unpitched.
            if (! alone) { deck.setStemAudio (DeckPlayer::musicStem, sine (660.0, 8.0)); gains[(size_t) DeckPlayer::musicStem] = 1.0f; }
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
            const double heard = alone ? frequency (out, (int) rate) : peak (out, (int) rate / 2, 50.0, 250.0);
            const double cents = heard > 0.0 ? 1200.0 * std::log2 (heard / want) : 9999.0;
            std::cout << (alone ? "alone " : "live  ") << "tempo " << c.tempo << " pitch " << c.pitchSt << " key lock " << c.keep
                      << " stem " << c.stemSt << " synced " << c.synced << ": " << heard << " Hz, want " << want << " (" << cents << " cents)";
            if (std::abs (cents) > 10.0) { std::cout << "  FAIL"; ++failures; }
            if (! alone)
            {
                // The music beside it keeps the channel's pitch.
                const double wantMusic = 660.0 * (c.keep || c.stemSt != 0.0f ? std::pow (2.0, c.pitchSt / 12.0) : (double) d.sourceRateMultiplier);
                const double music = peak (out, (int) rate / 2, 400.0, 1200.0);
                const double off = 1200.0 * std::log2 (music / wantMusic);
                std::cout << "; music " << music << " Hz (" << off << " cents)";
                if (std::abs (off) > 10.0) { std::cout << "  FAIL"; ++failures; }
            }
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
        struct T { float tempo, pitchSt; bool keep; float stemSt = 0.0f; };
        for (const auto& c : { T { 1.0f, 0.0f, false }, T { 1.024f, 2.0f, true }, T { 1.024f, 0.0f, true }, T { 1.024f, 0.0f, false }, T { 0.9376f, 0.0f, true },
                               T { 1.024f, 2.0f, true, -2.0f }, T { 0.9376f, 0.0f, false, -5.0f } })
        {
            DeckPlayer deck;
            deck.prepare (rate, 512, 2);
            deck.setCoherentStemPitch (coherent);
            std::array<float, DeckPlayer::numStemLanes> gains {}, pitches {};
            if (c.stemSt == 0.0f) { deck.setLoadedAudio (clicks); gains[(size_t) DeckPlayer::fullMixStem] = 1.0f; }
            else
            {
                // Clicks in a pitched drum stem, a 660 Hz music stem beside it unpitched.
                const auto clock = std::make_shared<DeckPlayer::LoadedAudio>();
                auto& cl = const_cast<DeckPlayer::LoadedAudio&> (*clock);
                cl.audio.setSize (2, 2); cl.audio.clear(); cl.sourceSampleRate = rate; cl.logicalLengthSamples = clicks->audio.getNumSamples();
                deck.setLoadedAudio (clock);
                deck.setStemAudio (DeckPlayer::drumsStem, clicks);
                auto quiet = sine (660.0, 20.0);
                const_cast<DeckPlayer::LoadedAudio&> (*quiet).audio.applyGain (0.1f);
                deck.setStemAudio (DeckPlayer::musicStem, quiet);
                gains[(size_t) DeckPlayer::drumsStem] = gains[(size_t) DeckPlayer::musicStem] = 1.0f;
                pitches[(size_t) DeckPlayer::drumsStem] = c.stemSt;
            }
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
            const double late = n > 0 ? sum / n : 999.0;
            std::cout << "timing: tempo " << c.tempo << " pitch " << c.pitchSt << " key lock " << c.keep << " stem " << c.stemSt << ": clicks land "
                      << late << " ms after the locked position (" << n << " clicks)";
            // A pitched stem lands with the rest: within 2 ms of the lock, as the
            // whole-channel stretcher does (0.4 ms).
            if (c.stemSt != 0.0f && (n < 8 || std::abs (late) > 2.0)) { std::cout << "  FAIL"; ++failures; }
            std::cout << std::endl;
        }
    }
    std::cout << (failures == 0 ? "StemDeck stem pitch contract ok" : "StemDeck stem pitch contract FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
