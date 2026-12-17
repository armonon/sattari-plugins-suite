// Stem prints: perform a real take through the processor, let it print clean stems,
// and check them against what was recorded.
//   * the four stems add back up to the deck's own recording, sample for sample
//   * a stem switched off live is still there in its print, in time
//   * a channel that was stopped keeps going, so a block can be pulled out
//   * blocks start and end where the performer switched things
//   * with key lock and a tempo change (the stretched path) the timing still holds
//   * a plug-in hosted on a stem is in its print: same state as at the take's start,
//     same moves at the same samples, latency taken off; one that cannot be opened
//     for printing is named and the stem printed dry
// Material: generated tones and clicks. This proves the mechanism, not how any
// separation sounds. The hosted insert is a processor built in to this test (no
// plug-in file is needed in CI); a real Sattari VST3 is also tried when one is
// installed on this Mac, and the result says which ran.
#include "TestPlatform.h"
#include "MainPluginProcessor.h"
#include "BlocksModel.h"
#include <cmath>
#include <iostream>
#include <atomic>
#include <thread>

namespace sp = stemdeck::stemprint;
namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
constexpr int kBlock = 512;
constexpr int kPrintWaitSteps = 30000; // x 10 ms
constexpr double kRate = 48000.0;
double at (int block) { return block * kBlock / kRate; }

bool writeWav (const juce::File& f, const juce::AudioBuffer<float>& b, double rate)
{
    std::unique_ptr<juce::OutputStream> os (f.createOutputStream());
    juce::WavAudioFormat wav;
    auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (rate).withNumChannels (2).withBitsPerSample (24));
    return w != nullptr && w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
}
juce::AudioBuffer<float> readAll (const juce::File& f)
{
    juce::AudioFormatManager m; m.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (m.createReaderFor (f));
    juce::AudioBuffer<float> b;
    if (r != nullptr) { b.setSize (2, (int) r->lengthInSamples); r->read (&b, 0, b.getNumSamples(), 0, true, true); }
    return b;
}
// Print order: vocals, drums, bass, other. One of each, and their mix.
struct Track { juce::File mix; std::array<juce::File, 4> stems; };
Track makeTrack (const juce::File& dir, const juce::String& name, double seconds, double rate, double detune)
{
    Track t; t.mix = dir.getChildFile (name + ".wav");
    const int n = (int) (seconds * rate);
    juce::AudioBuffer<float> mix (2, n); mix.clear();
    const double beat = 60.0 / 120.0 * rate;
    for (int s = 0; s < 4; ++s)
    {
        juce::AudioBuffer<float> b (2, n);
        for (int i = 0; i < n; ++i)
        {
            const double x = i / rate * juce::MathConstants<double>::twoPi * detune, ph = std::fmod ((double) i, beat) / beat;
            const float v = (float) (s == 0 ? 0.12 * std::sin (x * 880.0) * (0.7 + 0.3 * std::sin (x * 0.7))
                                   : s == 1 ? 0.3 * std::exp (-ph * 30.0) * std::sin (x * 2400.0 * (1.0 - ph * 0.2))
                                   : s == 2 ? 0.2 * std::sin (x * 55.0) : 0.1 * std::sin (x * 330.0));
            b.setSample (0, i, v); b.setSample (1, i, v * (s == 3 ? 0.6f : 0.95f));
        }
        for (int c = 0; c < 2; ++c) mix.addFrom (c, 0, b, c, 0, n);
        t.stems[(size_t) s] = dir.getChildFile (name + "-" + juce::String (s) + ".wav");
        writeWav (t.stems[(size_t) s], b, rate);
    }
    writeWav (t.mix, mix, rate);
    return t;
}
double rms (const juce::AudioBuffer<float>& b, double from, double to)
{
    const int a = (int) (from * kRate), n = juce::jmin (b.getNumSamples(), (int) (to * kRate)) - a;
    return n > 0 ? (double) b.getRMSLevel (0, a, n) : 0.0;
}
// Residual of recording minus the named prints, in dB relative to the recording.
double residual (const juce::AudioBuffer<float>& rec, const std::vector<juce::AudioBuffer<float>>& prints,
                 std::initializer_list<int> stems, double from, double to)
{
    double error = 0.0, power = 1.0e-12;
    const int end = juce::jmin (rec.getNumSamples(), (int) (to * kRate));
    for (int i = (int) (from * kRate); i < end; ++i)
    {
        double sum = 0.0;
        for (const int s : stems) sum += prints[(size_t) s].getSample (0, i) / sp::kHeadroom;
        const double r = rec.getSample (0, i);
        error += (r - sum) * (r - sum); power += r * r;
    }
    return 10.0 * std::log10 (error / power + 1.0e-12);
}
// Short-time energy of the top end, one value per half millisecond: where the hits are.
// Comparing waveforms would not do, because a steady tone matches itself a cycle later.
std::vector<double> hits (const std::vector<float>& x)
{
    constexpr int hop = 24;
    std::vector<double> out;
    for (size_t i = 8; i + hop < x.size(); i += hop)
    {
        double e = 0.0;
        for (int k = 0; k < hop; ++k) { const double d = x[i + (size_t) k] - 2.0 * x[i + (size_t) k - 4] + x[i + (size_t) k - 8]; e += d * d; }
        out.push_back (std::sqrt (e / hop));
    }
    double mean = 0.0; for (const double v : out) mean += v / (double) out.size();
    for (double& v : out) v -= mean;
    return out;
}
std::pair<double, double> alignment (const juce::AudioBuffer<float>& rec, const std::vector<juce::AudioBuffer<float>>& prints,
                                     std::initializer_list<int> stems, double from, double to)
{
    const int a = (int) (from * kRate), n = (int) (to * kRate) - a;
    std::vector<float> x ((size_t) n), y ((size_t) n, 0.0f);
    for (int i = 0; i < n; ++i)
    {
        x[(size_t) i] = rec.getSample (0, a + i);
        for (const int s : stems) y[(size_t) i] += prints[(size_t) s].getSample (0, a + i) / sp::kHeadroom;
    }
    const auto u = hits (x), v = hits (y);
    double best = -2.0; int lag = 0;
    for (int d = -60; d <= 60; ++d)
    {
        double xy = 0.0, xx = 1.0e-12, yy = 1.0e-12;
        for (int i = 60; i + 60 < (int) u.size(); ++i)
        { const double p = u[(size_t) i], q = v[(size_t) (i + d)]; xy += p * q; xx += p * p; yy += q * q; }
        if (const double c = xy / std::sqrt (xx * yy); c > best) { best = c; lag = d; }
    }
    return { lag * 0.5, best };
}
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }

void set (MainPluginProcessor& p, const juce::String& id, float value)
{
    auto* q = p.parameters().getParameter (id);
    if (q == nullptr) { check (false, "parameter " + id); return; }
    q->setValueNotifyingHost (q->convertTo0to1 (value));
}
void load (MainPluginProcessor& p, int deck, const Track& t, bool stems)
{
    p.loadDeckFileAsync (deck, t.mix, {});
    for (int i = 0; i < 400 && p.getDeckPath (deck) != t.mix.getFullPathName(); ++i) pump (20);
    if (stems) for (int s = 0; s < 4; ++s) p.loadDeckStemFileAsync (deck, sp::kPlayerLane[(size_t) s], t.stems[(size_t) s], {});
    auto ready = [&] { for (int s = 0; s < 4; ++s) if (p.getDeckStemPath (deck, sp::kPlayerLane[(size_t) s]).isEmpty()) return false; return true; };
    for (int i = 0; stems && i < 400 && ! ready(); ++i) pump (20);
    check (p.getDeckPath (deck) == t.mix.getFullPathName() && (! stems || ready()), "track loaded on channel " + juce::String (deck + 1));
}

void take (const juce::File& dir, const juce::String& name, bool stretched, bool stems)
{
    std::cout << name << std::endl;
    const auto a = makeTrack (dir, name + "-a", 40.0, 44100.0, 1.0), b = makeTrack (dir, name + "-b", 40.0, 48000.0, 1.12);
    MainPluginProcessor p;
    p.setStemPrintingEnabled (true);
    p.prepareToPlay (kRate, kBlock);
    while (p.getNumChannels() < 2) p.addChannel();
    load (p, 0, a, stems); load (p, 1, b, stems);
    set (p, "beatSync", 0.0f); set (p, "hostSync", 0.0f);
    for (const auto* d : { "deckA", "deckB" }) { set (p, juce::String (d) + "KeyLock", stretched ? 1.0f : 0.0f); set (p, juce::String (d) + "Sync", 0.0f); }
    if (stretched) { set (p, "beatSync", 1.0f); set (p, "masterBpm", 126.0f); set (p, "deckASync", 1.0f); set (p, "deckBSync", 1.0f); }
    if (stems) for (const auto* d : { "deckA", "deckB" }) set (p, juce::String (d) + "StemFullGain", 0.0f);   // as the app does once stems are in
    pump (200);

    p.setNonRealtime (true);
    juce::AudioBuffer<float> audio (2, kBlock); juce::MidiBuffer midi;
    for (int i = 0; i < 40; ++i) { audio.clear(); p.processBlock (audio, midi); }
    const auto master = dir.getChildFile (name + ".wav");
    check (p.beginMasterRecording (master), "recording starts");
    for (int block = 0; block < 1500; ++block)
    {
        if (block == 20)   set (p, "deckAPlay", 1.0f);
        if (block == 500)  p.setStemMutedDispatched (0, stemdeck::blocks::kDisplayToProcessorStem[0], true);   // vocals off
        if (block == 600)  set (p, "deckBPlay", 1.0f);
        if (block == 800)  set (p, "deckAFader", 0.5f);
        if (block == 1000) set (p, "deckAPlay", 0.0f);
        audio.clear(); p.processBlock (audio, midi);
        if (block % 64 == 63) p.serviceDeferredActions();
    }
    p.stopMasterRecording();
    p.setNonRealtime (false);

    const auto* status = p.getStemPrintStatus (master);
    check (status != nullptr, "stopping the take starts a stem print");
    if (status == nullptr) return;
    const auto began = juce::Time::getMillisecondCounterHiRes();
    // Up to 300 s; returns as soon as the print is done. A stretched print took
    // 85 s at load ~150 (2026-12-12), past the old 60 s wait.
    for (int i = 0; i < kPrintWaitSteps && p.getStemPrintStatus (master)->state == MainPluginProcessor::StemPrintState::printing; ++i) pump (10);
    std::cout << "  ..   printed " << juce::String (2 * 4 * at (1500), 1) << " s of stems in "
              << juce::String ((juce::Time::getMillisecondCounterHiRes() - began) / 1000.0, 2) << " s" << std::endl;
    const auto* channels = p.getStemPrints (master);
    check (channels != nullptr && channels->size() == 2, "both channels are printed");
    if (channels == nullptr || channels->size() != 2) { std::cout << p.getStemPrintStatus (master)->message << std::endl; return; }

    const auto& first = channels->front();
    check (first.separated == stems, stems ? "uses the separated files" : "says the stems came from the quick split");
    std::vector<juce::AudioBuffer<float>> prints;
    for (const auto& f : first.files) prints.push_back (readAll (f));
    const auto source = readAll (dir.getChildFile (name + "-deck-A-source.wav"));
    check (source.getNumSamples() > 0 && prints[0].getNumSamples() == source.getNumSamples(), "prints are as long as the take");

    const double whole = residual (source, prints, { 0, 1, 2, 3 }, at (60), at (490));
    const double muted = residual (source, prints, { 1, 2, 3 }, at (520), at (990));
    std::cout << "  ..   residual " << juce::String (whole, 1) << " dB whole, " << juce::String (muted, 1) << " dB with vocals off" << std::endl;
    if (stems && ! stretched)
    {
        check (whole < -80.0, "the four stems add up to the channel's recording");
        check (muted < -80.0, "with vocals off, the other three do");
    }
    if (stems && stretched)
        // The stretcher works on each stem alone here and on the mix live, so the
        // waveforms are alike but not equal. Timing and level are what must hold.
        for (const double t : { 60.0, 260.0, 520.0, 780.0 })
        {
            const auto [ms, likeness] = t < 500.0 ? alignment (source, prints, { 0, 1, 2, 3 }, at ((int) t), at ((int) t) + 2.0)
                                                  : alignment (source, prints, { 1, 2, 3 }, at ((int) t), at ((int) t) + 2.0);
            std::cout << "  ..   at " << juce::String (at ((int) t), 1) << " s: " << juce::String (ms, 2) << " ms apart, likeness " << juce::String (likeness, 3) << std::endl;
            check (std::abs (ms) < 3.0 && likeness > 0.7, "stretched stems stay in time with the recording");
        }
    const double before = rms (prints[0], at (200), at (490));
    check (before > 0.01, "the vocal print has the vocal in it");
    check (std::abs (rms (prints[0], at (520), at (990)) / before - 1.0) < 0.25, "the vocal is still printed after it was switched off");
    for (int s = 0; s < 4; ++s)
        check (rms (prints[(size_t) s], at (1100), at (1490)) > 0.005, stemdeck::blocks::stemName (s) + " keeps going after the channel was stopped");
    check (rms (prints[1], 0.0, at (19)) < 1.0e-5, "nothing is printed before the channel first played");

    const sp::Region* vocals = nullptr; const sp::Region* drums = nullptr; int count = 0;
    for (const auto& r : first.regions) { ++count; if (r.stem == 0) vocals = &r; if (r.stem == 1) drums = &r; }
    check (count == 4 && vocals != nullptr && drums != nullptr, "one block per stem on the first channel");
    if (vocals == nullptr || drums == nullptr) return;
    check (std::abs (vocals->start - at (20)) < 0.03 && std::abs (vocals->end - at (500)) < 0.03, "the vocal block ends where vocals were switched off");
    check (std::abs (drums->end - at (1000)) < 0.03, "the drum block ends where the channel stopped");
    check (vocals->until > at (1499), "the vocal can be pulled out to the end of the take");
    check (vocals->label == a.mix.getFileNameWithoutExtension(), "blocks carry the track name");
    const float loud = sp::levelAt (drums->curve, at (700)), quiet = sp::levelAt (drums->curve, at (900));
    check (loud > 0.1f && std::abs (quiet / loud - 0.5f) < 0.06f, "the fader move is in the block's level");
    const auto pulled = sp::levelForTrim (*vocals, vocals->start, vocals->end + 4.0);
    check (std::abs (sp::levelAt (pulled, vocals->end + 3.0) - sp::levelAt (vocals->curve, vocals->end - 1.0)) < 0.01f, "a pulled-out vocal keeps its level");
    const auto text = sp::toText (*drums); const auto back = sp::fromText (text);
    check (back != nullptr && back->curve.size() == drums->curve.size() && back->until == drums->until, "a block survives saving");
}

// A channel that played the DSP fast-tier stems (what plays while neural separation
// is still running) is printed from the fast tier, regenerated from the song, not
// from neural stems or the quick split. Until 2026-12-13 it fell back to the quick
// split, or to neural stems that arrived later, so the print was not what was heard.
void fastTierTake (const juce::File& dir, const juce::String& name)
{
    std::cout << name << std::endl;
    const auto a = makeTrack (dir, name + "-a", 40.0, 44100.0, 1.0);
    MainPluginProcessor p;
    p.setStemPrintingEnabled (true);
    p.prepareToPlay (kRate, kBlock);
    load (p, 0, a, false);
    // The replay pin is the deterministic way to put a channel on the fast tier: the
    // lanes it installs are the ones StemProvider's fast tier publishes live.
    p.pinDeckStemTier (0, MainPluginProcessor::stemTierFast);
    set (p, "beatSync", 0.0f); set (p, "hostSync", 0.0f); set (p, "deckAKeyLock", 0.0f); set (p, "deckASync", 0.0f);
    // The full-mix gain stays at unity: fast-tier lanes are corrections over the song,
    // not stems played beside it (the app only zeroes it for native, direct regions).
    pump (200);
    check (p.getDeckStemTier (0) == MainPluginProcessor::stemTierFast, "the channel plays the fast-tier stems");

    p.setNonRealtime (true);
    juce::AudioBuffer<float> audio (2, kBlock); juce::MidiBuffer midi;
    for (int i = 0; i < 40; ++i) { audio.clear(); p.processBlock (audio, midi); }
    const auto master = dir.getChildFile (name + ".wav");
    check (p.beginMasterRecording (master), "recording starts");
    for (int block = 0; block < 1100; ++block)
    {
        if (block == 20)   set (p, "deckAPlay", 1.0f);
        if (block == 500)  p.setStemMutedDispatched (0, stemdeck::blocks::kDisplayToProcessorStem[0], true);   // vocals off
        if (block == 1000) set (p, "deckAPlay", 0.0f);
        audio.clear(); p.processBlock (audio, midi);
        if (block % 64 == 63) p.serviceDeferredActions();
    }
    p.stopMasterRecording();
    p.setNonRealtime (false);
    for (int i = 0; i < kPrintWaitSteps && p.getStemPrintStatus (master) != nullptr
                    && p.getStemPrintStatus (master)->state == MainPluginProcessor::StemPrintState::printing; ++i) pump (10);
    const auto* channels = p.getStemPrints (master);
    check (channels != nullptr && channels->size() == 1, "the channel is printed");
    if (channels == nullptr || channels->size() != 1)
    {
        const auto* st = p.getStemPrintStatus (master);
        std::cout << "  ..   print status " << (st == nullptr ? juce::String ("none") : juce::String ((int) st->state) + ": " + st->message)
                  << ", channels " << (channels == nullptr ? -1 : (int) channels->size()) << std::endl;
        return;
    }
    const auto& c = channels->front();
    check (c.fastTier && ! c.separated, "the print says it is the fast tier");
    std::vector<juce::AudioBuffer<float>> prints;
    for (const auto& f : c.files) prints.push_back (readAll (f));
    const auto source = readAll (dir.getChildFile (name + "-deck-A-source.wav"));
    check (source.getNumSamples() > 0 && prints[0].getNumSamples() == source.getNumSamples(), "prints are as long as the take");
    const double whole = residual (source, prints, { 0, 1, 2, 3 }, at (60), at (490));
    const double muted = residual (source, prints, { 1, 2, 3 }, at (520), at (990));
    const double vocalShare = rms (prints[0], at (200), at (490));
    std::cout << "  ..   residual " << juce::String (whole, 1) << " dB whole, " << juce::String (muted, 1) << " dB with vocals off" << std::endl;
    check (whole < -80.0, "the four fast-tier prints add up to what was heard");
    check (muted < -80.0, "with vocals off, the other three do");
    check (vocalShare > 0.001, "the fast-tier vocal print is not empty");
}

// The filter and send a stem had live have to be in its print. The clean recording is
// taken before them, so this one is checked against the channel's finished recording.
void stemEffects (const juce::File& dir, const juce::String& name, bool stems)
{
    std::cout << name << std::endl;
    const auto a = makeTrack (dir, name + "-a", 24.0, 44100.0, 1.0);
    MainPluginProcessor p;
    p.setStemPrintingEnabled (true);
    p.prepareToPlay (kRate, kBlock);
    load (p, 0, a, stems);
    for (const auto* id : { "beatSync", "hostSync", "deckAKeyLock", "deckASync" }) set (p, id, 0.0f);
    if (stems) set (p, "deckAStemFullGain", 0.0f);
    pump (200);
    const auto lane = [] (int stem, const char* what) { return "deckAStem" + DeckPlayer::stemLaneId (sp::kPlayerLane[(size_t) stem]) + what; };

    p.setNonRealtime (true);
    juce::AudioBuffer<float> audio (2, kBlock); juce::MidiBuffer midi;
    for (int i = 0; i < 40; ++i) { audio.clear(); p.processBlock (audio, midi); }
    const auto master = dir.getChildFile (name + ".wav");
    check (p.beginMasterRecording (master), "recording starts");
    for (int block = 0; block < 1000; ++block)
    {
        if (block == 20)  set (p, "deckAPlay", 1.0f);
        if (block == 200) { set (p, lane (0, "Send"), 0.6f); set (p, lane (1, "Filt"), 0.25f); }
        if (block == 500) { set (p, lane (0, "Filt"), 0.8f); set (p, lane (0, "Send"), 0.0f); }
        if (block == 800) for (int s : { 0, 1 }) { set (p, lane (s, "Filt"), 0.5f); set (p, lane (s, "Send"), 0.0f); }
        audio.clear(); p.processBlock (audio, midi);
        if (block % 64 == 63) p.serviceDeferredActions();
    }
    p.stopMasterRecording();
    p.setNonRealtime (false);
    // Up to 300 s; returns as soon as the print is done. A stretched print took
    // 85 s at load ~150 (2026-12-12), past the old 60 s wait.
    for (int i = 0; i < kPrintWaitSteps && p.getStemPrintStatus (master) != nullptr
                    && p.getStemPrintStatus (master)->state == MainPluginProcessor::StemPrintState::printing; ++i) pump (10);
    const auto* channels = p.getStemPrints (master);
    check (channels != nullptr && channels->size() == 1, "the channel is printed");
    if (channels == nullptr || channels->size() != 1) return;
    check (! channels->front().stemPluginsUsed, "built-in effects are not reported as missing");
    std::vector<juce::AudioBuffer<float>> prints;
    for (const auto& f : channels->front().files) prints.push_back (readAll (f));
    auto finished = readAll (dir.getChildFile (name + "-deck-A.wav"));
    const auto clean = readAll (dir.getChildFile (name + "-deck-A-source.wav"));
    check (finished.getNumSamples() == prints[0].getNumSamples() && clean.getNumSamples() == finished.getNumSamples(), "prints are as long as the take");
    // The finished recording also carries the channel's own level; nothing moved it.
    const double level = rms (finished, at (60), at (190)) / rms (clean, at (60), at (190));
    finished.applyGain ((float) (1.0 / juce::jmax (1.0e-6, level)));
    auto halved = clean; halved.applyGain (sp::kHeadroom);   // the clean recording at the prints' scale
    for (const auto& [from, to, what] : { std::tuple { 60, 190, "before any effect" }, { 220, 490, "echo on the vocal, filter on the drums" },
                                          { 520, 790, "filters on both" }, { 820, 990, "after they were put back" } })
    {
        const double left = residual (finished, prints, { 0, 1, 2, 3 }, at (from), at (to));
        std::cout << "  ..   " << what << ": " << juce::String (left, 1) << " dB left over (without the effects "
                  << juce::String (residual (finished, { halved }, { 0 }, at (from), at (to)), 1) << " dB)" << std::endl;
        if (stems) check (left < -70.0, juce::String ("the stems add up to what was heard, ") + what);
    }
}

// A stand-in for a hosted effect, with everything that makes printing one hard:
// a saved state, a parameter that is smoothed, a filter and an echo that keep ringing
// (so the print must start from the same place and run the same blocks), and latency.
class PrintTestInsert final : public juce::AudioProcessor
{
public:
    static constexpr int kLatency = 96, kEcho = 2400;
    PrintTestInsert() : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                                         .withOutput ("Out", juce::AudioChannelSet::stereo()))
    {
        addParameter (gain = new juce::AudioParameterFloat (juce::ParameterID { "gain", 1 }, "Gain", 0.0f, 2.0f, 1.0f));
        addParameter (tone = new juce::AudioParameterFloat (juce::ParameterID { "tone", 1 }, "Tone", 0.0f, 1.0f, 0.5f));
        setLatencySamples (kLatency);
    }
    const juce::String getName() const override { return "Print test insert"; }
    void prepareToPlay (double, int) override
    {
        for (auto& d : delay) d.assign (kLatency + 1, 0.0f);
        for (auto& e : echo) e.assign (kEcho, 0.0f);
        low = { 0.0f, 0.0f }; write = echoWrite = 0;
        smoothed = gain->get();
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override
    { return l.getMainInputChannelSet() == juce::AudioChannelSet::stereo() && l.getMainOutputChannelSet() == l.getMainInputChannelSet(); }
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        const float a = 0.05f + 0.9f * tone->get(), target = gain->get();
        for (int i = 0; i < b.getNumSamples(); ++i)
        {
            smoothed += (target - smoothed) * 0.002f;
            for (int c = 0; c < 2; ++c)
            {
                float& y = low[(size_t) c];
                y += a * (b.getSample (c, i) - y);
                const float wet = y + 0.4f * echo[(size_t) c][(size_t) echoWrite];
                echo[(size_t) c][(size_t) echoWrite] = wet;
                delay[(size_t) c][(size_t) write] = wet * smoothed;
                b.setSample (c, i, delay[(size_t) c][(size_t) ((write + 1) % (kLatency + 1))]);
            }
            write = (write + 1) % (kLatency + 1);
            echoWrite = (echoWrite + 1) % kEcho;
        }
    }
    double getTailLengthSeconds() const override { return 1.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& m) override
    { juce::MemoryOutputStream o (m, false); o.writeFloat (gain->get()); o.writeFloat (tone->get()); }
    void setStateInformation (const void* data, int size) override
    {
        juce::MemoryInputStream in (data, (size_t) size, false);
        *gain = in.readFloat(); *tone = in.readFloat();
    }
    juce::AudioParameterFloat* gain = nullptr;
    juce::AudioParameterFloat* tone = nullptr;
private:
    std::array<std::vector<float>, 2> delay, echo;
    std::array<float, 2> low {};
    float smoothed = 1.0f;
    int write = 0, echoWrite = 0;
};

// The finished channel recording against the sum of the prints, at the lag and level
// that fit best: what was heard live against what Arrange keeps.
struct Fit { int lag = 0; double gain = 1.0, db = 0.0; };
Fit bestFit (const juce::AudioBuffer<float>& heard, const std::vector<juce::AudioBuffer<float>>& prints, double from, double to, int maxLag)
{
    Fit best; best.db = 1.0e9;
    const int a = (int) (from * kRate), b = juce::jmin ((int) (to * kRate), heard.getNumSamples() - maxLag);
    for (int lag = 0; lag <= maxLag; ++lag)
    {
        double hs = 0.0, ss = 0.0, hh = 1.0e-12;
        for (int c = 0; c < 2; ++c)
            for (int i = a; i < b; ++i)
            {
                double sum = 0.0;
                for (const auto& pr : prints) sum += pr.getSample (c, i) / sp::kHeadroom;
                const double h = heard.getSample (c, i + lag);
                hs += h * sum; ss += sum * sum; hh += h * h;
            }
        const double g = ss > 0.0 ? hs / ss : 1.0;
        const double err = hh - 2.0 * g * hs + g * g * ss;   // sum (h - g s)^2
        const double db = 10.0 * std::log10 (juce::jmax (1.0e-30, err) / hh);
        if (db < best.db) best = { lag, g, db };
    }
    return best;
}

juce::File findSattariInsert()
{
    // Only plug-ins HostGraph trusts in-process; a sandboxed one is never printed.
    for (const auto* name : { "Morph EQ", "Sattari Auto Pitch", "Sattari Royal Chain" })
        for (const auto& dir : { juce::File::getSpecialLocation (juce::File::userHomeDirectory).getChildFile ("Library/Audio/Plug-Ins/VST3"),
                                 juce::File ("/Library/Audio/Plug-Ins/VST3") })
            if (const auto f = dir.getChildFile (juce::String (name) + ".vst3"); f.exists()) return f;
    return {};
}

// An honest latency insert: a pure delay that reports exactly its delay. Through it
// the wet signal IS the input delayed by the latency, so a correctly aligned chain
// gives that same delayed input at any mix, bypassed or not, with no seam.
class PureDelay final : public juce::AudioProcessor
{
public:
    static constexpr int kLatency = 300;
    PureDelay() : AudioProcessor (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                                    .withOutput ("Out", juce::AudioChannelSet::stereo()))
    { setLatencySamples (kLatency); }
    const juce::String getName() const override { return "Pure delay"; }
    void prepareToPlay (double, int) override { for (auto& l : line) l.assign (kLatency, 0.0f); pos = 0; }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& l) const override
    { return l.getMainInputChannelSet() == juce::AudioChannelSet::stereo() && l.getMainOutputChannelSet() == l.getMainInputChannelSet(); }
    void processBlock (juce::AudioBuffer<float>& b, juce::MidiBuffer&) override
    {
        for (int i = 0; i < b.getNumSamples(); ++i)
        {
            for (int c = 0; c < 2; ++c)
            {
                auto* s = b.getWritePointer (c);
                const float out = line[(size_t) c][(size_t) pos];
                line[(size_t) c][(size_t) pos] = s[i];
                s[i] = out;
            }
            pos = (pos + 1) % kLatency;
        }
    }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}
private:
    std::array<std::vector<float>, 2> line;
    int pos = 0;
};

// With chain mix below 1, processChain used to blend the wet signal with an
// UNDELAYED dry copy (a comb filter), and a bypassed chain returned the input
// undelayed while the stem compensation still counted its latency. Both are
// checked here on the live chain and on the print's copy, which must agree
// sample for sample. Generated test signal.
void dryPathAlignment()
{
    std::cout << "dry path and bypass alignment" << std::endl;
    constexpr int L = PureDelay::kLatency, blocks = 200, length = blocks * kBlock;
    juce::AudioBuffer<float> input (2, length), expected (2, length);
    juce::Random random (7);
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < length; ++i)
            input.setSample (c, i, 0.3f * std::sin (0.031f * (float) i + (float) c)
                                   + 0.2f * std::sin (0.0071f * (float) i) + 0.1f * (random.nextFloat() - 0.5f));
    expected.clear();
    for (int c = 0; c < 2; ++c) expected.copyFrom (c, L, input, c, 0, length - L);

    // The moves: half mix, chain bypass, un-bypass, chain bypass at half mix, back on,
    // quarter mix, then the INSERT's own bypass (PureDelay has no bypass parameter,
    // so JUCE would call its default processBlockBypassed, which does not delay).
    enum class Kind { mix, chainBypass, insertBypass };
    struct Move { int block; Kind kind; float value; };
    const std::vector<Move> moves { { 50, Kind::mix, 0.5f }, { 90, Kind::chainBypass, 1 }, { 110, Kind::chainBypass, 0 },
                                    { 120, Kind::chainBypass, 1 }, { 130, Kind::mix, 1.0f }, { 150, Kind::chainBypass, 0 },
                                    { 170, Kind::mix, 0.25f }, { 180, Kind::mix, 1.0f }, { 185, Kind::insertBypass, 1 },
                                    { 192, Kind::insertBypass, 0 } };
    // One block where the audio thread misses the chain lock (a graph edit in flight).
    constexpr int kMissBlock = 30, kMissFade = 64;
    const int missStart = kMissBlock * kBlock;

    // A missed lock also means the insert never saw that block, so for its latency
    // after the miss its own output is from before the gap. processChain plays the
    // delayed dry signal over that stretch; it is measured on its own.
    const int afterMiss = missStart + kBlock + L;
    auto error = [&] (const juce::AudioBuffer<float>& got, int from, int to, int skipFrom, int skipTo)
    {
        double diff = 0.0, ref = 0.0;
        for (int c = 0; c < 2; ++c)
            for (int i = from * kBlock; i < to * kBlock; ++i)
            {
                if (i >= skipFrom && i < skipTo) continue;
                const double e = (double) got.getSample (c, i) - expected.getSample (c, i);
                diff += e * e; ref += (double) expected.getSample (c, i) * expected.getSample (c, i);
            }
        return 10.0 * std::log10 ((diff + 1e-30) / (ref + 1e-30));
    };

    // Live.
    HostGraph host;
    host.prepare (kRate, kBlock, 2);
    const auto chain = HostGraph::stemChain (0, 3);
    check (host.addBuiltInProcessor (chain, [] { return std::make_unique<PureDelay>(); }), "a latency insert is hosted on a stem");
    check (host.getChainLatencySamples (chain) == L, "the chain reports its latency");
    juce::AudioBuffer<float> live (2, length);
    juce::MidiBuffer midi;
    bool latencyHeld = true;
    for (int b = 0; b < blocks; ++b)
    {
        for (const auto& m : moves)
            if (m.block == b)
            {
                if (m.kind == Kind::mix) host.setChainMix (chain, m.value);
                if (m.kind == Kind::chainBypass) host.setChainBypassed (chain, m.value > 0.5f);
                if (m.kind == Kind::insertBypass) host.setChainPluginBypassed (chain, 0, m.value > 0.5f);
            }
        if (host.getChainLatencySamples (chain) != L) latencyHeld = false;
        juce::AudioBuffer<float> block (2, kBlock);
        for (int c = 0; c < 2; ++c) block.copyFrom (c, 0, input, c, b * kBlock, kBlock);
        midi.clear();
        if (b == kMissBlock)
        {
            std::atomic<int> stage { 0 };
            std::thread holder ([&]
            {
                const juce::ScopedLock held (host.chainLockForTesting (chain));
                stage = 1;
                while (stage.load() == 1) std::this_thread::yield();
            });
            while (stage.load() == 0) std::this_thread::yield();
            host.processChain (chain, block, midi);
            stage = 2;
            holder.join();
        }
        else host.processChain (chain, block, midi);
        for (int c = 0; c < 2; ++c) live.copyFrom (c, b * kBlock, block, c, 0, kBlock);
    }
    const double liveHalf = error (live, 52, 90, 0, 0), liveBypass = error (live, 90, 150, 0, 0),
                 liveInsert = error (live, 184, 196, 0, 0),
                 liveMiss = error (live, kMissBlock, kMissBlock + 1, missStart, missStart + kMissFade),
                 liveGap = error (live, kMissBlock + 1, kMissBlock + 2, afterMiss, (kMissBlock + 2) * kBlock),
                 liveAll = error (live, 1, blocks, missStart, missStart + kMissFade);
    std::cout << "  ..   live, against the input delayed by " << L << ": half mix " << juce::String (liveHalf, 1)
              << " dB, chain bypass on/off " << juce::String (liveBypass, 1) << " dB, insert bypass on/off "
              << juce::String (liveInsert, 1) << " dB, lock-miss block after its " << kMissFade << "-sample fade "
              << juce::String (liveMiss, 1) << " dB, whole run " << juce::String (liveAll, 1) << " dB" << std::endl
              << "  ..   after the missed block, the insert's own output for its " << L << " samples of latency: "
              << juce::String (liveGap, 1) << " dB (the delayed dry signal plays until it has caught up)" << std::endl;
    check (liveHalf < -100.0, "live, half mix through a latency insert does not comb filter");
    check (liveBypass < -100.0, "live, bypassing the chain keeps it on the same delay, toggles included");
    check (liveInsert < -100.0, "live, bypassing an insert that does not delay in its own bypass keeps its latency");
    check (liveMiss < -100.0, "live, a block that misses the chain lock still plays on the chain's delay");
    check (liveGap < -100.0, "live, after a missed block the stale insert output is not heard");
    check (liveAll < -100.0, "live, every move stays aligned sample for sample");
    check (latencyHeld, "live, the latency the stem compensation reads never changes");

    // The print's copy of the chain, driven by the same moves as logged moves.
    sp::InsertChain print;
    std::vector<std::unique_ptr<juce::AudioProcessor>> processors;
    processors.push_back (std::make_unique<PureDelay>());
    HostGraph::PrintChain start;
    start.inserts.resize (1);
    start.inserts[0].name = "Pure delay";
    check (print.prepare (std::move (processors), start, kRate, kBlock), "the print copies the chain");
    check (print.latencySamples() == L, "the print knows the chain's latency");
    juce::AudioBuffer<float> printed (2, length);
    for (int b = 0; b < blocks; ++b)
    {
        for (const auto& m : moves)
            if (m.block == b)
            {
                sp::InsertMove move {};
                move.kind = m.kind == Kind::mix ? sp::InsertMove::Kind::chainMix
                          : m.kind == Kind::chainBypass ? sp::InsertMove::Kind::chainBypass : sp::InsertMove::Kind::insertBypass;
                move.value = m.value;
                print.apply (move);
            }
        juce::AudioBuffer<float> block (2, kBlock);
        for (int c = 0; c < 2; ++c) block.copyFrom (c, 0, input, c, b * kBlock, kBlock);
        print.process (block, kBlock);
        for (int c = 0; c < 2; ++c) printed.copyFrom (c, b * kBlock, block, c, 0, kBlock);
    }
    float most = 0.0f;
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < length; ++i)
            if (i < missStart || i >= afterMiss + kMissFade)   // the print never misses a lock
                most = juce::jmax (most, std::abs (printed.getSample (c, i) - live.getSample (c, i)));
    check (error (printed, 1, blocks, 0, 0) < -100.0, "print, every move stays aligned sample for sample");
    check (most == 0.0f, "the print equals the live chain bit for bit (outside the lock-miss block)");
}

enum class Insert { builtIn, goneAtPrint, sattari };

void hostedInsert (const juce::File& dir, const juce::String& name, Insert kind)
{
    std::cout << name << std::endl;
    const auto a = makeTrack (dir, name + "-a", 24.0, 44100.0, 1.0);
    MainPluginProcessor p;
    p.setStemPrintingEnabled (true);
    p.prepareToPlay (kRate, kBlock);
    load (p, 0, a, true);
    for (const auto* id : { "beatSync", "hostSync", "deckAKeyLock", "deckASync" }) set (p, id, 0.0f);
    set (p, "deckAStemFullGain", 0.0f);
    const int chain = (int) HostGraph::stemChain (0, sp::hostStemIndex (0));   // the vocal
    juce::String insertName;
    if (kind == Insert::sattari)
    {
        const auto file = findSattariInsert();
        juce::VST3PluginFormat vst3;
        juce::OwnedArray<juce::PluginDescription> found;
        vst3.findAllTypesForFile (found, file.getFullPathName());
        if (found.isEmpty()) { std::cout << "  ..   could not read " << file.getFileName() << std::endl; return; }
        bool done = false, ok = false;
        juce::String why;
        p.loadPluginDescriptionToChainAsync (chain, *found[0], [&] (bool success, juce::String error) { done = true; ok = success; why = error; });
        for (int i = 0; i < 500 && ! done; ++i) pump (20);
        if (! ok) std::cout << "  ..   load " << (done ? "failed: " + why : juce::String ("timed out after 10 s")) << std::endl;
        check (ok, "hosted " + found[0]->name + " on the vocal");
        if (! ok) return;
        insertName = found[0]->name;
    }
    else
    {
        auto made = std::make_shared<int> (0);
        const bool gone = kind == Insert::goneAtPrint;
        check (p.addBuiltInChainProcessor (chain, [made, gone]() -> std::unique_ptr<juce::AudioProcessor>
               { return gone && (*made)++ > 0 ? nullptr : std::make_unique<PrintTestInsert>(); }),
               "hosted the test insert on the vocal");
        insertName = "Print test insert";
    }
    auto* live = p.getChainPluginProcessor (chain, 0);
    check (live != nullptr, "the live insert is reachable");
    if (live == nullptr) return;
    // Its state before the take differs from a fresh instance's, so a print that
    // started from defaults would not match.
    auto& params = live->getParameters();
    int moved = -1;
    for (int i = 0; i < params.size() && moved < 0; ++i)
        if (params[i]->isAutomatable() && ! params[i]->getName (64).containsIgnoreCase ("bypass")) moved = i;
    if (kind != Insert::sattari)
    {
        auto* t = dynamic_cast<PrintTestInsert*> (live);
        t->gain->setValueNotifyingHost (t->gain->convertTo0to1 (1.5f));
        t->tone->setValueNotifyingHost (t->tone->convertTo0to1 (0.2f));
    }
    pump (200);

    p.setNonRealtime (true);
    juce::AudioBuffer<float> audio (2, kBlock); juce::MidiBuffer midi;
    for (int i = 0; i < 40; ++i) { audio.clear(); p.processBlock (audio, midi); }
    const auto master = dir.getChildFile (name + ".wav");
    check (p.beginMasterRecording (master), "recording starts");
    for (int block = 0; block < 1000; ++block)
    {
        if (block == 20) set (p, "deckAPlay", 1.0f);
        if (block == 300 && moved >= 0)
        {
            const float to = std::fmod (params[moved]->getValue() + 0.35f, 1.0f);
            p.setInsertParameterDispatched (chain, 0, moved, HostGraph::stableParameterId (*params[moved], moved), to);
        }
        if (block == 450) p.setInsertBypassDispatched (chain, 0, true);
        if (block == 520) p.setInsertBypassDispatched (chain, 0, false);
        if (block == 650) p.setChainMixDispatched (chain, 0.5f);
        if (block == 900) set (p, "deckAPlay", 0.0f);
        audio.clear(); p.processBlock (audio, midi);
        if (block % 64 == 63) p.serviceDeferredActions();
    }
    p.stopMasterRecording();
    p.setNonRealtime (false);
    // Up to 300 s; returns as soon as the print is done. A stretched print took
    // 85 s at load ~150 (2026-12-12), past the old 60 s wait.
    for (int i = 0; i < kPrintWaitSteps && p.getStemPrintStatus (master) != nullptr
                    && p.getStemPrintStatus (master)->state == MainPluginProcessor::StemPrintState::printing; ++i) pump (10);
    const auto* channels = p.getStemPrints (master);
    check (channels != nullptr && channels->size() == 1, "the channel is printed");
    if (channels == nullptr || channels->size() != 1) return;
    const auto& c = channels->front();
    std::vector<juce::AudioBuffer<float>> prints;
    for (const auto& f : c.files) prints.push_back (readAll (f));
    const auto heard = readAll (dir.getChildFile (name + "-deck-A.wav"));
    const auto clean = readAll (dir.getChildFile (name + "-deck-A-source.wav"));
    check (heard.getNumSamples() == prints[0].getNumSamples(), "prints are as long as the take");

    if (kind == Insert::goneAtPrint)
    {
        check (c.stemPluginsUsed && ! c.pluginsPrinted[0] && c.pluginsLeftOut[0].contains (insertName),
               "an insert that cannot be opened to print is named on its stem: " + c.pluginsLeftOut[0]);
        check (c.pluginsLeftOut[1].isEmpty() && c.pluginsLeftOut[2].isEmpty() && c.pluginsLeftOut[3].isEmpty(), "and only on that stem");
        const double dry = residual (clean, prints, { 0, 1, 2, 3 }, at (60), at (890));
        std::cout << "  ..   dry stems against the clean recording: " << juce::String (dry, 1) << " dB" << std::endl;
        check (dry < -80.0, "the stem is printed dry instead, as before");
        return;
    }
    check (! c.stemPluginsUsed && c.pluginsPrinted[0] && c.pluginsLeftOut[0].isEmpty(), "the insert is printed, nothing is reported missing");
    const int maxLag = 2048;
    // Before the move, across the move, through the bypass and the half mix, then all of it.
    for (const auto& [from, to, what] : { std::tuple { 40, 290, "state from the take's start" }, { 300, 440, "after the parameter move" },
                                          { 455, 515, "insert bypassed" }, { 660, 890, "chain at half mix" }, { 40, 890, "the whole take" } })
    {
        const auto fit = bestFit (heard, prints, at (from), at (to), maxLag);
        const auto dryFit = bestFit (heard, { clean }, at (from), at (to), maxLag);
        std::cout << "  ..   " << what << ": " << juce::String (fit.db, 1) << " dB left over at " << fit.lag
                  << " samples, level " << juce::String (fit.gain, 3) << " (a dry print: " << juce::String (dryFit.db, 1) << " dB)" << std::endl;
        if (juce::String (what) == "the whole take")
        {
            // Where the print and the take differ most, at the whole take's lag, and
            // whether the chain missed its lock during the take (a missed block plays dry).
            double worst = -400.0; int worstAt = 0;
            for (int w = 40; w < 890; w += 10)
            {
                double e = 0.0, h2 = 1.0e-12;
                for (int c = 0; c < 2; ++c)
                    for (int i = (int) (at (w) * kRate); i < (int) (at (w + 10) * kRate) && i + fit.lag < heard.getNumSamples(); ++i)
                    {
                        double sum = 0.0;
                        for (const auto& pr : prints) sum += pr.getSample (c, i) / sp::kHeadroom;
                        const double h = heard.getSample (c, i + fit.lag), d = h - fit.gain * sum;
                        e += d * d; h2 += h * h;
                    }
                if (const double db = 10.0 * std::log10 (juce::jmax (1.0e-30, e) / h2); db > worst) { worst = db; worstAt = w; }
            }
            std::cout << "  ..   worst stretch: " << juce::String (worst, 1) << " dB in blocks " << worstAt << "-" << worstAt + 10
                      << "; the chain missed its lock in " << p.getChainLockMisses (chain) << " blocks" << std::endl;
            const double bound = -70.0;
            check (fit.db < bound, "the print equals what was heard, within " + juce::String (bound, 0) + " dB, " + insertName);
            check (dryFit.db > fit.db + 20.0, "and a dry print would not have");
            // The channel recording carries the chain's latency; the print has it taken off.
            check (fit.lag == p.getChainPluginProcessor (chain, 0)->getLatencySamples(), "the print sits the chain's latency ahead of the delayed recording");
        }
    }
}

void curves()
{
    std::cout << "level curves" << std::endl;
    sp::Region r; r.stem = 0; r.start = 10; r.end = 50; r.from = 0; r.until = 100; r.tail = 8;
    r.curve = { { 10, 0.8f }, { 42, 0.8f }, { 50, 0.0f } };
    auto longer = sp::levelForTrim (r, 10, 66);
    check (std::abs (sp::levelAt (longer, 57) - 0.8f) < 1e-4f && sp::levelAt (longer, 66) < 1e-4f && std::abs (sp::levelAt (longer, 62) - 0.4f) < 0.01f,
           "the performed fade moves with the end");
    auto shorter = sp::levelForTrim (r, 10, 30);
    check (std::abs (sp::levelAt (shorter, 21) - 0.8f) < 1e-4f && sp::levelAt (shorter, 30) < 1e-4f, "and back again");
    const auto left = sp::sliced (r, 10, 66, 10, 40), right = sp::sliced (r, 10, 66, 40, 66);
    bool same = true;
    for (double t = 10.0; t < 66.0; t += 0.5)
    {
        const bool l = t < 40.0;
        const auto c = l ? sp::levelForTrim (left, 10, 40) : sp::levelForTrim (right, 40, 66);
        same = same && std::abs (sp::levelAt (c, t) - sp::levelAt (longer, t)) < 1e-3f;
    }
    check (same, "splitting a block does not change its level");
    check (sp::fromText ("{\"stem\":9}") == nullptr && sp::fromText ("junk") == nullptr, "damaged saved blocks are refused");
}
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    const auto temp = juce::File::getSpecialLocation (juce::File::tempDirectory);
    // Folders a killed run (a ctest timeout) left behind, an hour or more old.
    for (const auto& old : temp.findChildFiles (juce::File::findDirectories, false, "songboard-stem-print*"))
        if (old.getLastModificationTime() < juce::Time::getCurrentTime() - juce::RelativeTime::hours (1)) old.deleteRecursively();
    const auto dir = temp.getNonexistentChildFile ("songboard-stem-print", "", false);
    dir.createDirectory();
    // By hand: `StemDeckStemPrint fast-tier` runs that one case (ctest runs them all).
    if (argc > 1 && juce::String (argv[1]) == "fast-tier")
    {
        fastTierTake (dir, "fast-tier");
        if (failures == 0) dir.deleteRecursively();
        else std::cout << "  ..   kept the takes for a look: " << dir.getFullPathName() << std::endl;
        std::cout << (failures == 0 ? "STEM_PRINT_OK" : "STEM_PRINT_FAILED") << std::endl;
        return failures == 0 ? 0 : 1;
    }
    curves();
    dryPathAlignment();
    take (dir, "plain", false, true);
    take (dir, "stretched", true, true);
    take (dir, "quick-split", false, false);
    fastTierTake (dir, "fast-tier");
    stemEffects (dir, "effects", true);
    stemEffects (dir, "effects-quick-split", false);
    hostedInsert (dir, "hosted-insert", Insert::builtIn);
    hostedInsert (dir, "hosted-insert-gone", Insert::goneAtPrint);
    if (const auto sattari = findSattariInsert(); sattari.exists())
    {
        // Another live process mid-load (ctest -j2, or the app beside a DAW) must not
        // get this plug-in quarantined: its pedal names a process that is still
        // running. A shared pedal file did exactly that until 2026-12-12.
        const auto hostDir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                 .getChildFile ("Sattari/StemDeck/HostGraph");
        hostDir.createDirectory();
        const auto otherPedal = hostDir.getChildFile ("load_pedal-" + juce::String ((juce::int64) testplatform::someOtherProcessId()) + ".txt");
        const bool planted = ! otherPedal.existsAsFile() && otherPedal.replaceWithText (sattari.getFullPathName());
        hostedInsert (dir, "hosted-sattari", Insert::sattari);
        if (planted) otherPedal.deleteFile();
    }
    else std::cout << "hosted-sattari\n  ..   no Sattari VST3 installed here: the built-in test insert stands in" << std::endl;
    // Takes and prints run to gigabytes over many runs: keep them only to look at a failure.
    if (failures == 0) dir.deleteRecursively();
    else std::cout << "  ..   kept the takes for a look: " << dir.getFullPathName() << std::endl;
    std::cout << (failures == 0 ? "STEM_PRINT_OK" : "STEM_PRINT_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
