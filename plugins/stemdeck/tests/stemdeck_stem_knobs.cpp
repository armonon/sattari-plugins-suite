// Stem knob contract: the djay-style "turn a stem down the moment the track is
// loaded" behaviour, proven on the real TrackDeckBody render path.
//
//   A. INSTANT    — no separated stems exist yet. Killing the bass knob removes
//                   the low end through the live crossover split, while the top
//                   end survives.
//   B. GLIDE      — a kill is a ~30 ms ramp, not a per-block step: no click, no
//                   zipper. Holds on the live-split path at two block sizes
//                   (the glide is timed in samples, not blocks) and on the
//                   prepared-stem path (DeckPlayer's per-sample glide).
//   C. ENGAGE     — leaving unity switches the live separator in mid-playback.
//                   The split sums to an allpass of the input, not the input,
//                   so it is crossfaded in: no sample step, no level jump.
//   D. RETURN     — bringing a knob back to 100 restores the dry signal exactly,
//                   and the separator bypasses again once the glide arrives.
//
// SYNTHETIC SIGNALS ONLY: sines stand in for a bass line and a top line. This
// proves the control path and its timing, not separation quality on music.
//
//   StemDeckStemKnobs -> prints STEMKNOBS_OK on success
#include "TrackDeckBody.h"
#include <iostream>
#include <cmath>
#include <vector>

namespace
{
constexpr double kRate = 44100.0;
constexpr int kChans = 2;
int failures = 0;

void check (bool ok, const char* what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << "\n";
    if (! ok) ++failures;
}

std::shared_ptr<const DeckPlayer::LoadedAudio> makeTones (double lowHz, float lowAmp,
                                                          double highHz, float highAmp,
                                                          double seconds, const char* name)
{
    auto a = std::make_shared<DeckPlayer::LoadedAudio>();
    const int n = (int) std::round (kRate * seconds);
    a->audio.setSize (2, n);
    a->sourceSampleRate = kRate;
    a->path = juce::String ("synthetic://") + name;
    a->displayName = name;
    for (int i = 0; i < n; ++i)
    {
        const double t = (double) i / kRate;
        const float v = (float) (lowAmp  * std::sin (juce::MathConstants<double>::twoPi * lowHz  * t)
                               + highAmp * std::sin (juce::MathConstants<double>::twoPi * highHz * t));
        a->audio.setSample (0, i, v);
        a->audio.setSample (1, i, v);
    }
    a->analysis = TrackAnalyzer::analyze (a->audio, a->sourceSampleRate);
    return a;
}

// Goertzel magnitude of one frequency over a mono window.
double toneLevel (const std::vector<float>& x, size_t start, size_t length, double hz)
{
    const double w = juce::MathConstants<double>::twoPi * hz / kRate;
    const double coeff = 2.0 * std::cos (w);
    double s1 = 0.0, s2 = 0.0;
    for (size_t i = start; i < start + length && i < x.size(); ++i)
    {
        const double s0 = (double) x[i] + coeff * s1 - s2;
        s2 = s1; s1 = s0;
    }
    return std::sqrt (s1 * s1 + s2 * s2 - coeff * s1 * s2) * 2.0 / (double) length;
}

double peakAbs (const std::vector<float>& x, size_t start, size_t length)
{
    double p = 0.0;
    for (size_t i = start; i < start + length && i < x.size(); ++i) p = std::max (p, (double) std::abs (x[i]));
    return p;
}

double maxStep (const std::vector<float>& x, size_t start, size_t length)
{
    double m = 0.0;
    for (size_t i = std::max<size_t> (1, start); i < start + length && i < x.size(); ++i)
        m = std::max (m, (double) std::abs (x[i] - x[i - 1]));
    return m;
}

struct Rig
{
    TrackDeckBody body;
    BlockContext ctx;
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> scratch;
    int block;
    std::vector<float> out;   // left channel, whole run

    explicit Rig (int blockSize) : block (blockSize)
    {
        body.prepare (kRate, block, kChans);
        body.params.play = true;
        body.params.volume = 0.0f;
        body.params.fader = 1.0f;
        body.params.beatSync = false;   // plain playback; no project clock in this rig
        ctx.numSamples = block;
        ctx.leftBusGain = ctx.rightBusGain = 1.0f;
        ctx.midi = &midi;
        ctx.transport.bpm = 120.0;
        scratch.setSize (kChans, block);
    }

    void run (int blocks)
    {
        for (int b = 0; b < blocks; ++b)
        {
            scratch.clear();
            body.processInto (scratch, ctx);
            for (int i = 0; i < block; ++i) out.push_back (scratch.getSample (0, i));
        }
    }
    float& gain (int lane) { return body.params.stemGainPercent[(size_t) lane]; }
};

// Kill one stem at a block boundary; report the envelope of the killed tone.
struct KillResult { double before, at5ms, after60ms, stepBefore, stepDuring; bool finite; };

KillResult killAndMeasure (Rig& rig, int lane, double hz, int warmBlocks)
{
    rig.run (warmBlocks);
    const size_t change = rig.out.size();
    rig.gain (lane) = 0.0f;
    rig.run ((int) std::ceil (0.25 * kRate / rig.block));

    const size_t win = (size_t) std::round (kRate / hz) * 2;   // two periods
    KillResult r {};
    r.before    = toneLevel (rig.out, change - win, win, hz);
    r.at5ms     = peakAbs (rig.out, change, (size_t) (0.005 * kRate));
    r.after60ms = toneLevel (rig.out, change + (size_t) (0.060 * kRate), win, hz);
    r.stepBefore = maxStep (rig.out, change - 2048, 2048);
    r.stepDuring = maxStep (rig.out, change, (size_t) (0.040 * kRate));
    r.finite = true;
    for (float v : rig.out) r.finite = r.finite && std::isfinite (v);
    return r;
}
}

int main()
{
    std::cout << "StemDeck stem knob contract (synthetic tones)\n";
    constexpr double kBassHz = 55.0, kTopHz = 2500.0;

    // ── A. Instant: the live split responds with no separated stems at all ──
    {
        Rig rig (512);
        rig.body.deckPlayer().setLoadedAudio (makeTones (kBassHz, 0.4f, kTopHz, 0.2f, 4.0, "instant.wav"));
        rig.run (16);
        const size_t probe = rig.out.size() - 4096;
        const double bassBefore = toneLevel (rig.out, probe, 4096, kBassHz);
        const double topBefore  = toneLevel (rig.out, probe, 4096, kTopHz);
        rig.gain (DeckPlayer::bassStem) = 0.0f;
        rig.run (24);
        const size_t after = rig.out.size() - 4096;
        const double bassAfter = toneLevel (rig.out, after, 4096, kBassHz);
        const double topAfter  = toneLevel (rig.out, after, 4096, kTopHz);
        const double bassDropDb = juce::Decibels::gainToDecibels (bassAfter / juce::jmax (1.0e-9, bassBefore), -120.0);
        const double topDropDb  = juce::Decibels::gainToDecibels (topAfter  / juce::jmax (1.0e-9, topBefore),  -120.0);
        std::cout << "       bass " << bassDropDb << " dB, top " << topDropDb << " dB\n";
        check (rig.body.deckPlayer().getStemAudio (DeckPlayer::bassStem) == nullptr,
               "no separated stems are loaded (the knob must work before separation)");
        check (bassDropDb < -12.0, "killing BASS on an unseparated track removes the low end (> 12 dB)");
        check (topDropDb > -3.0,  "killing BASS leaves the top line essentially intact (< 3 dB)");
        check (rig.body.getRealtimeSeparationBlocksForTest() > 0, "the live separator carried the kill");
    }

    // ── B. Glide on the live-split path, at two block sizes ──
    for (const int block : { 128, 512 })
    {
        Rig rig (block);
        rig.body.deckPlayer().setLoadedAudio (makeTones (kBassHz, 0.5f, kTopHz, 0.0f, 4.0, "glide.wav"));
        // Kill EVERY stem so the whole signal must fade, independent of how the
        // crossover divides a pure tone between lanes.
        rig.run ((int) std::ceil (0.5 * kRate / block));
        const size_t change = rig.out.size();
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane) rig.gain (lane) = 0.0f;
        rig.run ((int) std::ceil (0.25 * kRate / block));
        const double before = peakAbs (rig.out, change - 4096, 4096);
        const double at5    = peakAbs (rig.out, change, (size_t) (0.005 * kRate));
        const double at60   = peakAbs (rig.out, change + (size_t) (0.060 * kRate), 2048);
        const double stepBefore = maxStep (rig.out, change - 4096, 4096);
        const double stepDuring = maxStep (rig.out, change, (size_t) (0.040 * kRate));
        const juce::String label = "live split @" + juce::String (block) + ": ";
        std::cout << "       " << label << "before " << before << "  first 5 ms " << at5
                  << "  at 60 ms " << at60 << "  step " << stepBefore << " -> " << stepDuring << "\n";
        check (at5 > 0.6 * before, (label + "a kill glides - the first 5 ms is not already silent").toRawUTF8());
        check (at60 < 0.02 * before, (label + "the glide has arrived by 60 ms").toRawUTF8());
        check (stepDuring <= stepBefore * 1.25 + 1.0e-6, (label + "no click: no sample step larger than the tone's own").toRawUTF8());
    }

    // ── B'. Glide on the prepared-stem path (DeckPlayer per-sample glide) ──
    {
        Rig rig (512);
        auto silent = makeTones (kBassHz, 0.0f, kTopHz, 0.0f, 4.0, "silent-lane.wav");
        rig.body.deckPlayer().setLoadedAudio (makeTones (kBassHz, 0.5f, kTopHz, 0.0f, 4.0, "full.wav"));
        rig.gain (DeckPlayer::fullMixStem) = 0.0f;   // stems published: the original lane is out
        rig.body.deckPlayer().setStemAudio (DeckPlayer::bassStem, makeTones (kBassHz, 0.5f, kTopHz, 0.0f, 4.0, "bass-stem.wav"));
        for (int lane : { (int) DeckPlayer::drumsStem, (int) DeckPlayer::musicStem, (int) DeckPlayer::vocalsStem })
            rig.body.deckPlayer().setStemAudio (lane, silent);
        const auto r = killAndMeasure (rig, DeckPlayer::bassStem, kBassHz, 32);
        std::cout << "       prepared stems: before " << r.before << "  first 5 ms peak " << r.at5ms
                  << "  at 60 ms " << r.after60ms << "  step " << r.stepBefore << " -> " << r.stepDuring << "\n";
        check (r.finite, "prepared stems: output stays finite");
        check (r.before > 0.1, "prepared stems: the bass stem is what is audible");
        check (r.at5ms > 0.6 * r.before, "prepared stems: a kill glides rather than steps");
        check (r.after60ms < 0.02 * r.before, "prepared stems: the glide has arrived by 60 ms");
        check (r.stepDuring <= r.stepBefore * 1.25 + 1.0e-6, "prepared stems: no click during the kill");
    }

    // ── C/D. Engaging the separator mid-play is inaudible; returning is exact ──
    {
        Rig moved (512), dry (512);
        for (auto* rig : { &moved, &dry })
            rig->body.deckPlayer().setLoadedAudio (makeTones (kBassHz, 0.4f, kTopHz, 0.2f, 4.0, "engage.wav"));
        moved.run (24); dry.run (24);
        check (moved.body.getRealtimeSeparationBlocksForTest() == 0, "at unity the separator is bypassed");

        const size_t change = moved.out.size();
        moved.gain (DeckPlayer::vocalsStem) = 90.0f;     // a small, deliberate move
        moved.run (8); dry.run (8);
        double firstDiff = 0.0;
        for (size_t i = change; i < change + 16; ++i)
            firstDiff = std::max (firstDiff, (double) std::abs (moved.out[i] - dry.out[i]));
        const double stepBefore = maxStep (moved.out, change - 4096, 4096);
        const double stepDuring = maxStep (moved.out, change, (size_t) (0.040 * kRate));
        const double levelBefore = peakAbs (moved.out, change - 4096, 4096);
        const double levelAfter  = peakAbs (moved.out, change + 2048, 2048);
        std::cout << "       engage: |moved - dry| first 16 samples " << firstDiff
                  << "  step " << stepBefore << " -> " << stepDuring
                  << "  peak " << levelBefore << " -> " << levelAfter << "\n";
        check (moved.body.getRealtimeSeparationBlocksForTest() > 0, "leaving unity engages the separator");
        check (firstDiff < 0.01, "engaging starts from the dry signal (crossfade, not a switch)");
        check (stepDuring <= stepBefore * 1.25 + 1.0e-6, "engaging the separator mid-play does not click");
        check (levelAfter > 0.8 * levelBefore && levelAfter < 1.1 * levelBefore,
               "a small vocal move on a bass+top signal keeps the overall level");

        moved.gain (DeckPlayer::vocalsStem) = 100.0f;
        moved.run (24); dry.run (24);
        const auto engagedBlocks = moved.body.getRealtimeSeparationBlocksForTest();
        moved.run (8); dry.run (8);
        double tailDiff = 0.0;
        for (size_t i = moved.out.size() - 8 * 512; i < moved.out.size(); ++i)
            tailDiff = std::max (tailDiff, (double) std::abs (moved.out[i] - dry.out[i]));
        check (moved.body.getRealtimeSeparationBlocksForTest() == engagedBlocks,
               "after returning to 100 the separator bypasses again");
        check (tailDiff < 1.0e-6, "returning to 100 restores the dry signal exactly");
    }

    if (failures != 0)
    {
        std::cout << "STEMKNOBS_FAILED (" << failures << ")\n";
        return 1;
    }
    std::cout << "STEMKNOBS_OK\n";
    return 0;
}
