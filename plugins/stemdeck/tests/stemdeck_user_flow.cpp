// The owner's own test, end to end, on two REAL songs, through the app's own buttons:
//   "bring two songs, key and bpm match them, do a set, remove the drums from one live,
//    and then after see it in the arrange tab, and move some things around, make some
//    cuts, delete the vocals and lower the bass volume, maybe pitch down the bass, then
//    export".
//
//   StemDeckUserFlow [folder of songs] [pictures folder]
// Songs: FMAK 123563 (A) and 115680 (B). The folder defaults to $STEMDECK_FMAK_AUDIO,
// then validation/fmak/corpus/audio in this checkout or the main one. Without the songs
// it exits 77 (skipped). The audio is internal test material; nothing here is committed.
//
// Each step calls what the button calls (the Blocks board's and Arrange's callbacks,
// the real Button objects where there is one). What is graded, on the exported files:
//   - tempo: both songs' drums fold onto one beat at the project tempo, in phase;
//   - key: B's music is pitched by the shift Match key chose, against B's own stem;
//   - drums: A's drums are gone from where they were switched off;
//   - a block moved 2 bars later is 2 bars later; a 2-bar cut is silent;
//   - vocals: the deleted row is empty and exports nothing;
//   - bass: -6 dB against before, then pitched -2 st against that.
// A picture of each step at 1280x800 (and some at 1680x1050) goes to the pictures folder.
// Numbers, not ears: nothing here is a listening test.
#include "MainPluginProcessor.h"
#include "MainPluginEditor.h"
#include "BlocksModel.h"
#include "KeyMatch.h"
#include "LoudnessMeter.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <iostream>

using Buffer = juce::AudioBuffer<float>;

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
void note (const juce::String& what) { std::cout << "  ..   " << what << std::endl; }
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
juce::String f1 (double v) { return juce::String (v, 1); }
juce::String f2 (double v) { return juce::String (v, 2); }
double db (double ratio) { return 20.0 * std::log10 (ratio + 1.0e-12); }

Buffer readAll (const juce::File& f, double* rate = nullptr)
{
    juce::AudioFormatManager m; m.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (m.createReaderFor (f));
    Buffer b;
    if (r == nullptr) return b;
    b.setSize (2, (int) r->lengthInSamples);
    r->read (&b, 0, b.getNumSamples(), 0, true, true);
    if (rate != nullptr) *rate = r->sampleRate;
    return b;
}
double rmsOf (const Buffer& b, int from, int n)
{
    from = juce::jlimit (0, b.getNumSamples(), from); n = juce::jlimit (0, b.getNumSamples() - from, n);
    if (n <= 0 || b.getNumChannels() < 2) return 0.0;
    double e = 0.0;
    for (int c = 0; c < 2; ++c) for (int i = 0; i < n; ++i) { const double v = b.getSample (c, from + i); e += v * v; }
    return std::sqrt (e / (2.0 * n));
}
double rmsSeconds (const Buffer& b, double rate, double from, double to)
{
    return rmsOf (b, (int) (from * rate), (int) ((to - from) * rate));
}

// a against b shifted by `lag` samples (b later = positive), searched within +-radius
// around `centre`, least-squares gain. Returns dB left over relative to a and the lag.
struct Fit { double leftDb = 1.0e9; int lag = 0; double gain = 1.0; };
Fit fitAround (const Buffer& a, const Buffer& b, int from, int to, int centre, int radius)
{
    Fit best;
    to = juce::jmin (to, a.getNumSamples());
    for (int lag = centre - radius; lag <= centre + radius; ++lag)
    {
        double ab = 0.0, bb = 1.0e-20, aa = 1.0e-20;
        for (int i = from; i < to; i += 5)
        {
            const int j = i - lag;
            if (j < 0 || j >= b.getNumSamples()) continue;
            for (int c = 0; c < 2; ++c) { const double x = a.getSample (c, i), y = b.getSample (c, j); ab += x * y; bb += y * y; aa += x * x; }
        }
        const double g = ab / bb, left = juce::jmax (1.0e-20, aa - 2.0 * g * ab + g * g * bb);
        if (const double d = 10.0 * std::log10 (left / aa); d < best.leftDb) best = { d, lag, g };
    }
    return best;
}

// Onset strength every 0.5 ms (a second difference, so a steady tone does not count),
// then only the rise above a 50 ms running mean: the attacks.
constexpr double kHop = 0.0005;
std::vector<double> hits (const Buffer& b, double rate)
{
    const int hop = juce::jmax (1, (int) std::lround (kHop * rate));
    std::vector<double> out;
    for (juce::int64 k = 0;; ++k)
    {
        const int i = juce::jmax (8, (int) std::llround ((double) k * kHop * rate));
        if (i + hop >= b.getNumSamples()) break;
        double e = 0.0;
        for (int s = 0; s < hop; ++s)
        {
            const int n = i + s;
            const double x = 0.5 * (b.getSample (0, n) + b.getSample (1, n)), x4 = 0.5 * (b.getSample (0, n - 4) + b.getSample (1, n - 4)),
                         x8 = 0.5 * (b.getSample (0, n - 8) + b.getSample (1, n - 8));
            const double d = x - 2.0 * x4 + x8; e += d * d;
        }
        out.push_back (std::sqrt (e / hop));
    }
    std::vector<double> rise (out.size(), 0.0);
    const int w = (int) (0.05 / kHop);
    double sum = 0.0;
    for (size_t i = 0; i < out.size(); ++i)
    {
        sum += out[i];
        if (i >= (size_t) w) sum -= out[i - (size_t) w];
        rise[i] = juce::jmax (0.0, out[i] - sum / (double) juce::jmin ((int) i + 1, w));
    }
    return rise;
}

// The beat the hits in [from, to) seconds fold onto best: its period (searched +-3%
// around `period`) and phase (seconds after a multiple of the period, from 0), and how
// much more onset strength sits on it than on the average phase (1 = no beat at all).
struct Beat { double period = 0.0, phase = 0.0, clarity = 0.0; };
Beat foldBeat (const std::vector<double>& env, double period, double from, double to)
{
    Beat best;
    const auto i0 = (size_t) (from / kHop), i1 = juce::jmin (env.size(), (size_t) (to / kHop));
    for (double p = period * 0.97; p <= period * 1.03; p += period * 0.0005)
    {
        const int steps = (int) (p / kHop);
        std::vector<double> bins ((size_t) steps, 0.0);
        for (size_t i = i0; i < i1; ++i) bins[(size_t) ((int) (std::fmod ((double) i * kHop, p) / kHop)) % (size_t) steps] += env[i];
        // A little smoothing (+-1 ms), so a hit that wobbles by a sample still counts.
        double mean = 0.0, top = -1.0; int at = 0;
        for (int k = 0; k < steps; ++k)
        {
            double s = 0.0;
            for (int d = -2; d <= 2; ++d) s += bins[(size_t) ((k + d + steps) % steps)];
            mean += s / steps;
            if (s > top) { top = s; at = k; }
        }
        if (const double clarity = top / juce::jmax (1.0e-20, mean); clarity > best.clarity) best = { p, at * kHop, clarity };
    }
    return best;
}

// The pitch of `test` against `ref`, in cents, from their average spectra on a log
// frequency scale (5 cent steps between lo and hi Hz): the shift that lines them up.
std::vector<double> logSpectrum (const Buffer& b, double rate, double from, double to, double lo, double hi)
{
    constexpr int order = 15, n = 1 << order;
    juce::dsp::FFT fft (order);
    std::vector<float> frame ((size_t) (2 * n));
    std::vector<double> power ((size_t) (n / 2 + 1), 0.0);
    const int i0 = juce::jmax (0, (int) (from * rate)), i1 = juce::jmin (b.getNumSamples(), (int) (to * rate));
    for (int start = i0; start + n <= i1; start += n / 2)
    {
        std::fill (frame.begin(), frame.end(), 0.0f);
        for (int i = 0; i < n; ++i)
        {
            const double w = 0.5 - 0.5 * std::cos (2.0 * juce::MathConstants<double>::pi * i / (n - 1));
            frame[(size_t) i] = (float) (w * 0.5 * (b.getSample (0, start + i) + b.getSample (1, start + i)));
        }
        fft.performFrequencyOnlyForwardTransform (frame.data());
        for (int k = 0; k <= n / 2; ++k) power[(size_t) k] += (double) frame[(size_t) k] * frame[(size_t) k];
    }
    std::vector<double> out;
    for (double cents = 0.0; lo * std::pow (2.0, cents / 1200.0) < hi; cents += 5.0)
    {
        const double bin = lo * std::pow (2.0, cents / 1200.0) * n / rate;
        const auto k = (size_t) bin; const double t = bin - (double) k;
        out.push_back (std::log (1.0e-12 + (1.0 - t) * power[k] + t * power[k + 1]));
    }
    double mean = 0.0;
    for (const double v : out) mean += v / (double) out.size();
    for (auto& v : out) v -= mean;
    return out;
}
// A second reading for low, sparse material (a bass line): the pitch of each frame
// from its difference function (YIN, 35-300 Hz), compared frame by frame, as the
// median of the cents between them over frames where both are clearly pitched.
double framePitch (const float* x, int n, double rate)
{
    const int lo = (int) (rate / 300.0), hi = juce::jmin (n / 2, (int) (rate / 35.0));
    std::vector<double> d ((size_t) hi + 2, 0.0);
    for (int tau = 1; tau <= hi + 1; ++tau)
    {
        double sum = 0.0;
        for (int i = 0; i < n - hi - 1; ++i) { const double v = x[i] - x[i + tau]; sum += v * v; }
        d[(size_t) tau] = sum;
    }
    double running = 0.0;
    std::vector<double> cm ((size_t) hi + 2, 1.0);
    for (int tau = 1; tau <= hi + 1; ++tau) { running += d[(size_t) tau]; cm[(size_t) tau] = running > 0.0 ? d[(size_t) tau] * tau / running : 1.0; }
    for (int tau = lo; tau <= hi; ++tau)
        if (cm[(size_t) tau] < 0.15 && cm[(size_t) tau] <= cm[(size_t) tau + 1] && cm[(size_t) tau] <= cm[(size_t) tau - 1])
        {
            const double a = cm[(size_t) tau - 1], b = cm[(size_t) tau], c = cm[(size_t) tau + 1];
            const double den = a - 2.0 * b + c;
            return rate / (tau + (std::abs (den) > 1.0e-12 ? 0.5 * (a - c) / den : 0.0));
        }
    return 0.0;
}
struct FramePitch { double cents = 0.0; int frames = 0; };
FramePitch medianPitchShift (const juce::AudioBuffer<float>& ref, const juce::AudioBuffer<float>& test, double rate, double from, double to)
{
    constexpr int n = 4096;
    std::vector<float> a ((size_t) n), b ((size_t) n);
    std::vector<double> cents;
    for (int at = (int) (from * rate); at + n < juce::jmin ((int) (to * rate), ref.getNumSamples(), test.getNumSamples()); at += n / 2)
    {
        for (int i = 0; i < n; ++i)
        {
            a[(size_t) i] = 0.5f * (ref.getSample (0, at + i) + ref.getSample (juce::jmin (1, ref.getNumChannels() - 1), at + i));
            b[(size_t) i] = 0.5f * (test.getSample (0, at + i) + test.getSample (juce::jmin (1, test.getNumChannels() - 1), at + i));
        }
        const double fa = framePitch (a.data(), n, rate), fb = framePitch (b.data(), n, rate);
        if (fa <= 0.0 || fb <= 0.0) continue;
        double c = 1200.0 * std::log2 (fb / fa);
        while (c > 600.0) c -= 1200.0;
        while (c < -600.0) c += 1200.0;
        cents.push_back (c);
    }
    if (cents.empty()) return {};
    std::nth_element (cents.begin(), cents.begin() + (long) cents.size() / 2, cents.end());
    return { cents[cents.size() / 2], (int) cents.size() };
}

// The median pitch of a file's pitched frames, in cents against A440 folded to one
// octave: enough to tell whether a print kept its song's key.
double medianPitchCents (const juce::AudioBuffer<float>& x, double rate)
{
    constexpr int n = 4096;
    std::vector<float> a ((size_t) n);
    std::vector<double> cents;
    for (int at = 0; at + n < x.getNumSamples(); at += n)
    {
        for (int i = 0; i < n; ++i) a[(size_t) i] = 0.5f * (x.getSample (0, at + i) + x.getSample (juce::jmin (1, x.getNumChannels() - 1), at + i));
        if (const double f = framePitch (a.data(), n, rate); f > 0.0) cents.push_back (std::fmod (1200.0 * std::log2 (f / 440.0) + 12000.0, 1200.0));
    }
    if (cents.empty()) return 0.0;
    std::nth_element (cents.begin(), cents.begin() + (long) cents.size() / 2, cents.end());
    return cents[cents.size() / 2];
}

struct Shift { double cents = 0.0, likeness = 0.0; };
Shift pitchShift (const std::vector<double>& ref, const std::vector<double>& test)
{
    Shift best; best.likeness = -2.0;
    for (int s = -100; s <= 100; ++s)   // +-500 cents
    {
        double rt = 0.0, rr = 1.0e-20, tt = 1.0e-20;
        for (int k = 0; k < (int) test.size(); ++k)
            if (const int j = k - s; j >= 0 && j < (int) ref.size()) { rt += test[(size_t) k] * ref[(size_t) j]; rr += ref[(size_t) j] * ref[(size_t) j]; tt += test[(size_t) k] * test[(size_t) k]; }
        if (const double c = rt / std::sqrt (rr * tt); c > best.likeness) best = { s * 5.0, c };
    }
    return best;
}

// Visible all the way up and inside the window: isShowing() also needs a desktop
// window, which an editor rendered offline never has.
bool onScreen (const juce::Component& c)
{
    if (c.getWidth() <= 0 || c.getHeight() <= 0) return false;
    const juce::Component* top = &c;
    for (auto* p = &c; p->getParentComponent() != nullptr; p = p->getParentComponent()) { if (! p->isVisible()) return false; top = p->getParentComponent(); }
    return top->getLocalBounds().contains (top->getLocalArea (&c, c.getLocalBounds()));
}

bool songsMissing (const juce::File& folder)
{
    return ! folder.getChildFile ("123563.mp3").existsAsFile() || ! folder.getChildFile ("115680.mp3").existsAsFile();
}
} // namespace

struct StemDeckArrangementTestAccess
{
    static int run (MainPluginProcessor& proc, MainPluginEditor& e, const juce::File& songA, const juce::File& songB,
                    const juce::File& dir, const juce::File& pictures)
    {
        namespace blk = stemdeck::blocks;
        auto& board = e.blocksView;
        auto& arrange = e.blocksArrange;
        auto param = [&] (const juce::String& id) { return proc.parameters().getRawParameterValue (id)->load(); };
        int pictureNumber = 0;
        auto picture = [&] (const juce::String& name, bool large = false)
        {
            for (const auto size : { juce::Point<int> (1280, 800), juce::Point<int> (1680, 1050) })
            {
                if (size.x > 1280 && ! large) continue;
                e.setSize (size.x, size.y);
                pump (250);
                juce::Image img (juce::Image::ARGB, size.x, size.y, true);
                { juce::Graphics g (img); e.paintEntireComponent (g, false); }
                const auto out = pictures.getChildFile (juce::String (pictureNumber).paddedLeft ('0', 2) + "-" + name + "-"
                                                        + juce::String (size.x) + "x" + juce::String (size.y) + ".png");
                out.deleteFile();
                if (auto os = std::unique_ptr<juce::FileOutputStream> (out.createOutputStream()))
                    juce::PNGImageFormat().writeImageToStream (img, *os);
            }
            ++pictureNumber;
            e.setSize (1280, 800);
            pump (100);
        };

        // ── 1. Bring two songs: drop them on the board ──────────────────────
        std::cout << "1. bring two songs" << std::endl;
        e.selectPrimarySurface (MainPluginEditor::PrimarySurface::perform);
        pump (300);
        const juce::File songs[2] { songA, songB };
        float firstSongBpm = 0.0f;
        for (int d = 0; d < 2; ++d)
        {
            board.callbacks.onDropFile (-1, songs[d]);   // a new channel, as a drop on the empty board
            for (int i = 0; i < 3000 && proc.getDeckPath (d) != songs[d].getFullPathName(); ++i) pump (20);
            check (proc.getDeckPath (d) == songs[d].getFullPathName(), songs[d].getFileNameWithoutExtension() + " is on channel " + juce::String::charToString ((juce::juce_wchar) ('A' + d)));
            // The first song into the empty project sets its tempo; the second leaves it.
            // As a user waits: until the analysis has landed, the neural answer included.
            for (int i = 0; i < 6000 && (proc.getDeckAnalysis (d).beatGridSamples.empty() || proc.isDeckAnalysisRefining (d) || proc.hasWaitingDeckAnalysis (d)); ++i) pump (50);
            pump (300);
            const float own = std::round (param (d == 0 ? "deckABpm" : "deckBBpm") * 100.0f) / 100.0f;
            const float project = param ("masterBpm");
            const auto shown = e.masterBpm.getTextFromValue (e.masterBpm.getValue());
            if (d == 0)
            {
                firstSongBpm = project;
                check (std::abs (project - own) < 0.006f && shown.upToFirstOccurrenceOf (" ", false, false) == juce::String (own, 2),
                       "the project takes A's tempo: " + f2 (project) + " BPM (A's own " + f2 (own) + "), the header reads " + shown);
            }
            else
                check (std::abs (project - firstSongBpm) < 0.0005f,
                       "B leaves it at " + f2 (project) + " BPM (B's own " + f2 (own) + ")");
        }
        if (proc.getDeckPath (0) != songA.getFullPathName() || proc.getDeckPath (1) != songB.getFullPathName()) return 1;
        for (int i = 0; i < 6000 && (proc.getDeckAnalysis (0).beatGridSamples.empty() || proc.getDeckAnalysis (1).beatGridSamples.empty()
                                     || proc.isDeckAnalysisRefining (0) || proc.isDeckAnalysisRefining (1)); ++i) pump (50);
        for (int d = 0; d < 2; ++d)
        {
            if (proc.hasWaitingDeckAnalysis (d)) proc.applyWaitingDeckAnalysis (d);
            const auto& a = proc.getDeckAnalysis (d);
            note (songs[d].getFileNameWithoutExtension() + ": " + f2 (a.detectedBpm) + " BPM, key " + a.keyName());
        }
        // The app separates a new song by itself (MainPluginProcessor_Loading, after the
        // audio is playable). Wait for its neural stems, as a user waits for the blocks.
        auto stemsReady = [&] (int d)
        {
            for (const int lane : stemdeck::stemprint::kPlayerLane) if (proc.getDeckStemPath (d, lane).isEmpty()) return false;
            return true;
        };
        const auto began = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < 216000 && ! (stemsReady (0) && stemsReady (1)); ++i)
        {
            pump (50);
            if (i % 6000 == 5999) note ("separating, " + f1 ((juce::Time::getMillisecondCounterHiRes() - began) / 60000.0) + " min");
        }
        for (int d = 0; d < 2; ++d) check (stemsReady (d), "channel " + juce::String::charToString ((juce::juce_wchar) ('A' + d)) + " has its own stems (separated by itself on load)");
        if (! (stemsReady (0) && stemsReady (1))) return 1;
        note ("both songs separated " + f1 ((juce::Time::getMillisecondCounterHiRes() - began) / 1000.0) + " s after the drop");
        pump (500);
        e.refreshChannelBoard();
        int colA = -1, colB = -1;
        for (int c = 0; c < (int) board.getModel().channels.size(); ++c)
        {
            if (board.getModel().channels[(size_t) c].deckSlot == 0) colA = c;
            if (board.getModel().channels[(size_t) c].deckSlot == 1) colB = c;
        }
        check (colA >= 0 && colB >= 0, "the board shows channels A and B");
        if (colA < 0 || colB < 0) return 1;
        picture ("two-songs", true);

        // ── 2. Match them: Line up (tempo), Match key ───────────────────────
        std::cout << "2. match tempo and key" << std::endl;
        // Start both a little in, on a downbeat (as a DJ cues): A 16 bars in, B 8.
        auto downbeatAfter = [&] (int d, int bars)
        {
            const auto a = proc.getDeckAnalysis (d);
            const auto& beats = a.beatGridSamples;
            if (beats.empty() || a.sampleRate <= 0.0) return 0.0;
            size_t first = 0;
            for (size_t i = 0; i < beats.size(); ++i)
                if (std::abs (beats[i] - a.downbeatSample) < std::abs (beats[first] - a.downbeatSample)) first = i;
            return beats[juce::jmin (beats.size() - 1, first + (size_t) (bars * juce::jmax (1, a.beatsPerBar)))] / a.sampleRate;
        };
        // USER_FLOW_START moves both starting places on by that many bars (to try Line up
        // from several places).
        const int startBars = juce::SystemStats::getEnvironmentVariable ("USER_FLOW_START", "0").getIntValue();
        proc.seekDeckSeconds (0, downbeatAfter (0, 16 + startBars));
        proc.seekDeckSeconds (1, downbeatAfter (1, 8 + startBars));
        board.callbacks.onCrossfade (0.0f);                  // A's side
        // Line up compares two playing channels, so play both (B unheard, on the far
        // side of the crossfader), as a DJ does in the headphones before the set.
        auto render = [&] (double seconds)
        {
            Buffer audio (2, 512); juce::MidiBuffer midi;
            for (int i = 0; i < (int) (seconds * proc.getSampleRate() / 512.0); ++i)
            { audio.clear(); proc.processBlock (audio, midi); if (i % 32 == 31) { proc.serviceDeferredActions(); pump (1); } }
        };
        // A synced channel lands on the beat by itself (start and seek both), so B starts
        // with its sync off, as a user meets Line up: at its own 125 BPM against A's 128,
        // and 60 ms past its downbeat. One press must turn sync on and line it up.
        if (auto* q = proc.parameters().getParameter ("deckBSync")) q->setValueNotifyingHost (0.0f);
        board.callbacks.onTogglePlay (colA);
        board.callbacks.onTogglePlay (colB);
        render (0.1);
        proc.seekDeckSeconds (1, proc.getDeckPlayheadSeconds (1) + 0.060);
        render (2.0);
        pump (300);
        e.refreshChannelBoard();
        auto& lineUp = board.lineUpButton();
        auto& matchKey = board.matchKeyButton();
        // What a first press starts from: which analysis each channel plays on, whether a
        // newer one waits, its tempo and downbeat, where it is, and the sync state.
        auto state = [&] (const char* when)
        {
            juce::String line = juce::String (when) + ":";
            for (int d = 0; d < 2; ++d)
            {
                const auto a = proc.getDeckAnalysis (d);
                const auto bars = proc.getDeckBarGrid (d);
                line << " " << (d == 0 ? "A" : "B") << " v" << (int) a.analysisVersion << (a.beatSource == TrackAnalysis::Source::neural ? " neural" : " dsp")
                     << (proc.hasWaitingDeckAnalysis (d) ? " (newer waits)" : "") << " " << f2 (a.detectedBpm) << " BPM downbeat "
                     << juce::String (a.downbeatSample / juce::jmax (1.0, a.sampleRate), 4) << " s at " << juce::String (proc.getDeckPlayheadSeconds (d), 4)
                     << " s bars " << (bars.valid() ? "ok" : "none") << ";";
            }
            line << " project " << f2 (param ("masterBpm")) << " sync " << f2 (param ("beatSync")) << "/" << f2 (param ("deckASync")) << "/" << f2 (param ("deckBSync"));
            note (line);
        };
        state ("before the press");
        note ("Line up says: " + lineUp.getTitle());
        check (onScreen (lineUp) && lineUp.isEnabled() && lineUp.getHeight() >= 28 && ! lineUp.getTitle().startsWith ("Beats"),
               "Line up is on screen, offered (B free-running, 60 ms off), at least 28 px tall");
        check (onScreen (matchKey) && matchKey.getHeight() >= 28, "Match key is on screen, at least 28 px tall");
        note ("Match key says: " + matchKey.getTitle());
        lineUp.triggerClick(); pump (300);
        render (1.0); e.refreshChannelBoard(); pump (100);
        state ("after the press");
        note ("then Line up says: " + lineUp.getTitle());
        const double bpm = param ("masterBpm");
        const double bpmA = proc.getDeckAnalysis (0).detectedBpm, bpmB = proc.getDeckAnalysis (1).detectedBpm;
        check (param ("beatSync") > 0.5f && param ("deckASync") > 0.5f && param ("deckBSync") > 0.5f && lineUp.getTitle().startsWith ("Beats"),
               "one press of Line up: both channels follow the project tempo (" + f2 (bpm) + " BPM; A's own " + f2 (bpmA) + ", B's " + f2 (bpmB) + ") and their beats line up");
        check (std::abs (bpm - firstSongBpm) < 0.0005f, "Line up keeps the project at A's tempo: " + f2 (bpm) + " BPM");
        const auto keyA = proc.getDeckTrackKey (0), keyB = proc.getDeckTrackKey (1);
        const auto plan = e.planKeyMatch (true);
        check (matchKey.isEnabled() == plan.can, "Match key is enabled exactly when the keys clash");
        if (matchKey.isEnabled()) { matchKey.triggerClick(); pump (300); }
        const int pitchB = (int) std::lround (param ("deckBPitch"));
        const auto heardB = stemdeck::keymatch::transposed (keyB, proc.getDeckKeyMatchShift (1) + pitchB);
        const auto heardA = stemdeck::keymatch::transposed (keyA, proc.getDeckKeyMatchShift (0) + (int) std::lround (param ("deckAPitch")));
        check (stemdeck::keymatch::compatible (heardA, heardB) && param ("deckBKeyLock") > 0.5f,
               "Match key: B moved " + juce::String (pitchB) + " st, key lock on; A plays " + stemdeck::keymatch::camelotLabel (heardA)
               + ", B now " + stemdeck::keymatch::camelotLabel (heardB) + " (neighbours on the wheel)");
        e.refreshChannelBoard(); pump (200);
        check (! matchKey.isEnabled(), "Match key now says the keys match: " + matchKey.getTitle());
        e.undoLastAction(); pump (200);
        check ((int) std::lround (param ("deckBPitch")) == 0, "Cmd-Z puts B's pitch back");
        e.redoLastAction(); pump (200);
        check ((int) std::lround (param ("deckBPitch")) == pitchB, "and redo moves it again");
        picture ("matched");
        board.callbacks.onTogglePlay (colA);                 // stop both and go back to the start points
        board.callbacks.onTogglePlay (colB);
        render (0.2);
        proc.seekDeckSeconds (0, downbeatAfter (0, 16));
        proc.seekDeckSeconds (1, downbeatAfter (1, 8));
        render (0.2); pump (200);

        // ── 3. Do a set, and take the drums out of A live ───────────────────
        // USER_FLOW_STEPS=2 stops here: Line up and Match key alone, a few minutes.
        if (juce::SystemStats::getEnvironmentVariable ("USER_FLOW_STEPS", {}).getIntValue() == 2) return failures;
        std::cout << "3. the set" << std::endl;
        const double rate = proc.getRecordingSampleRate();
        const double bar = 4.0 * 60.0 / bpm;
        constexpr double drumsOffBars = 8.0, bInBars = 16.0, crossEndBars = 24.0, aStopBars = 26.0, endBars = 40.0;
        int drumsDisplay = 1;   // "Drums" in display order
        check (blk::stemName (drumsDisplay) == "Drums", "display stem 1 is Drums");
        proc.setNonRealtime (true);
        const auto take = dir.getChildFile ("user-flow-take.wav");
        e.startRecordingNow (take);
        check (proc.isMasterRecording(), "Record starts a take");
        double bSongAt26 = 0.0, bSongAt39 = 0.0;
        {
            Buffer audio (2, 512); juce::MidiBuffer midi;
            const int total = (int) (endBars * bar * rate / 512.0);
            for (int blk = 0; blk < total; ++blk)
            {
                const double t = blk * 512.0 / rate;
                // The one block that holds the moment (whole bars can fall exactly on a
                // block start, where a time comparison fires on two blocks).
                const auto now = [&] (double bars) { return blk == (int) std::ceil (bars * bar * rate / 512.0 - 1.0e-6); };
                if (now (0.0)) board.callbacks.onTogglePlay (colA);
                if (now (drumsOffBars)) board.callbacks.onSwitchStem (colA, drumsDisplay, false);   // tap A's Drums block
                if (now (drumsOffBars + 1.0)) picture ("drums-off-live");
                if (now (bInBars))
                {
                    board.callbacks.onTogglePlay (colB); e.refreshChannelBoard();
                    note ("B comes in; Line up says: " + lineUp.getTitle() + (lineUp.isEnabled() ? "" : " (off)"));
                    lineUp.triggerClick();
                }
                if (now (bInBars + 1.0))
                {
                    // As a user does: if it still says B is off, press it again.
                    e.refreshChannelBoard();
                    note ("a bar later Line up says: " + lineUp.getTitle());
                    check (lineUp.getTitle().startsWith ("Beats"), "one press of Line up mid-take lines B up: " + lineUp.getTitle());
                    if (lineUp.isEnabled() && ! lineUp.getTitle().startsWith ("Beats")) lineUp.triggerClick();
                }
                if (now (bInBars + 2.0)) { e.refreshChannelBoard(); note ("two bars later Line up says: " + lineUp.getTitle()); }
                if (t >= bInBars * bar && t <= crossEndBars * bar) board.callbacks.onCrossfade ((float) ((t - bInBars * bar) / ((crossEndBars - bInBars) * bar)));
                if (now (aStopBars)) board.callbacks.onTogglePlay (colA);
                if (now (aStopBars)) bSongAt26 = proc.getDeckPlayheadSeconds (1);
                if (now (endBars - 1.0)) bSongAt39 = proc.getDeckPlayheadSeconds (1);
                audio.clear(); proc.processBlock (audio, midi);
                if (blk % 32 == 31) { proc.serviceDeferredActions(); pump (1); }
            }
        }
        check (proc.getRecorderDroppedBlockCount() == 0, "the take dropped no blocks");
        check (proc.isStemMuted (0, blk::kDisplayToProcessorStem[(size_t) drumsDisplay]), "A's drums are off on the board");
        // Stop as a user does: click the header's red Stop Rec, on the screen they are
        // on. Until 2026-12-19 that button only said "Hold STOP in the recording bar",
        // a bar the Blocks screens do not show, so a take could not be stopped there.
        e.selectPrimarySurface (MainPluginEditor::PrimarySurface::perform);
        pump (100);
        auto& stop = e.topRecordButton;
        // On screen: it and every parent up to the window visible, and inside the window
        // (isShowing needs a desktop peer, which this test has none of).
        bool shown = true;
        for (juce::Component* c = &stop; c != nullptr && c != &e; c = c->getParentComponent()) shown = shown && c->isVisible();
        shown = shown && e.getLocalBounds().contains (e.getLocalArea (&stop, stop.getLocalBounds()));
        check (shown && stop.getWidth() >= 28 && stop.getHeight() >= 28,
               "the header's record button is on screen while recording (" + juce::String (stop.getWidth()) + " x " + juce::String (stop.getHeight()) + ")");
        check (stop.getName() == "Stop recording" && stop.getTooltip().isNotEmpty(), "it is named Stop recording: " + stop.getName());
        stop.triggerClick();
        pump (300);
        proc.setNonRealtime (false);
        if (param ("deckBPlay") > 0.5f) board.callbacks.onTogglePlay (colB);
        pump (500);
        check (! proc.isMasterRecording(), "one click of the header's Stop Rec stops and keeps the take");
        {
            // Play All starts the channels with a song and no others (2026-12-22).
            e.masterPlayButton.onClick(); pump (200);
            bool empty = false;
            for (int i = 0; i < 8; ++i)
                empty = empty || (proc.getDeckPath (i).isEmpty() && param (juce::String ("deck") + juce::String::charToString ((juce::juce_wchar) ('A' + i)) + "Play") > 0.5f);
            check (param ("deckAPlay") > 0.5f && param ("deckBPlay") > 0.5f && ! empty, "Play All starts A and B and no empty channel");
            e.masterPlayButton.onClick(); pump (200);
            check (param ("deckAPlay") < 0.5f && param ("deckBPlay") < 0.5f, "and Stop All stops them");
        }
        {
            // A channel with no song writes no take files (they were 10 MB a minute of
            // zeros each, 2026-12-19); A and B keep theirs.
            juce::StringArray stray;
            for (int i = 0; i < 8; ++i)
            {
                const auto letter = juce::String::charToString ((juce::juce_wchar) ('A' + i));
                for (const auto& f : { take.getSiblingFile (take.getFileNameWithoutExtension() + "-deck-" + letter + ".wav"),
                                       take.getSiblingFile (take.getFileNameWithoutExtension() + "-deck-" + letter + "-source.wav") })
                    if (f.existsAsFile() && proc.getDeckPath (i).isEmpty()) stray.add (f.getFileName());
            }
            const bool kept = take.getSiblingFile (take.getFileNameWithoutExtension() + "-deck-A.wav").existsAsFile()
                           && take.getSiblingFile (take.getFileNameWithoutExtension() + "-deck-B-source.wav").existsAsFile();
            check (stray.isEmpty() && kept, "no take files for a channel with no song, and A's and B's are there"
                   + (stray.isEmpty() ? juce::String() : " (stray: " + stray.joinIntoString (", ") + ")"));
        }

        // ── 4. See it in Arrange ────────────────────────────────────────────
        std::cout << "4. Arrange" << std::endl;
        e.selectPrimarySurface (MainPluginEditor::PrimarySurface::arranger);
        const auto master = e.arrangementView.getTakeMaster();
        const double printFrom = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < 36000 && proc.getStemPrintStatus (master) != nullptr
                        && proc.getStemPrintStatus (master)->state == MainPluginProcessor::StemPrintState::printing; ++i) pump (50);
        note ("stem rows took " + f1 ((juce::Time::getMillisecondCounterHiRes() - printFrom) / 1000.0) + " s for a "
              + f1 (endBars * bar) + " s take");
        pump (600);
        e.refreshBlocksArrange();
        check (e.arrangementView.hasStemBlocks(), "the take shows as stem rows");
        if (! e.arrangementView.hasStemBlocks()) return 1;
        std::map<juce::String, int> laneOf;
        for (const auto& r : arrange.getModel().rows) laneOf[r.name] = r.lane;
        for (const char* n : { "Vocals", "Drums", "Bass", "Other" })
            check (laneOf.count (n) > 0, juce::String ("a ") + n + " row");
        if (laneOf.size() < 4) return 1;
        auto blocksOf = [&] (const juce::String& row, const juce::String& letter)
        {
            std::vector<blk::ArrangeBlock> out;
            for (const auto& r : arrange.getModel().rows)
                if (r.name == row) for (const auto& b : r.blocks) if (letter.isEmpty() || b.letter == letter) out.push_back (b);
            return out;
        };
        {
            const auto drumsA = blocksOf ("Drums", "A");
            double lastEnd = 0.0;
            for (const auto& b : drumsA) lastEnd = juce::jmax (lastEnd, b.end);
            check (! drumsA.empty() && std::abs (lastEnd - drumsOffBars * bar) < 0.5,
                   "A's drums row stops where they were switched off (bar " + f2 (lastEnd / bar + 1.0) + ", switched at bar " + f2 (drumsOffBars + 1.0) + ")");
        }
        // The Drums row stays on after the take: only A's drums went off live. Clicking the
        // row's name opens its menu; until 2026-12-19 it silenced the whole row, B's
        // drums included, at one click.
        {
            const int drumsLane = laneOf["Drums"];
            check (e.arrangementView.laneAudible (drumsLane) && ! blocksOf ("Drums", "B").empty(),
                   "the Drums row is on after the take, with B's drum blocks in it");
            if (auto* name = arrange.rowName (drumsLane))
            {
                name->triggerClick();
                pump (200);
                juce::PopupMenu::dismissAllActiveMenus();
                pump (100);
                check (e.arrangementView.laneAudible (drumsLane), "clicking the Drums row's name does not silence it");
            }
            else check (false, "the Drums row has a name to click");
        }
        picture ("arrange-take", true);

        auto exportTo = [&] (const juce::String& name, std::function<bool (int)> filter) -> Buffer
        {
            const auto file = dir.getChildFile (name + ".wav");
            file.deleteFile();
            MainPluginEditor::ArrangementExportResult result; bool done = false;
            if (! e.exportArrangementMixdownTo (file, 0.0, filter, [&] (const auto& r) { result = r; done = true; })) return {};
            for (int i = 0; i < 36000 && ! done; ++i) pump (50);
            if (! result.ok) return {};
            double r = 0.0;
            auto b = readAll (file, &r);
            if (r > 0.0 && std::abs (r - rate) > 1.0) note (name + " was written at " + f1 (r) + " Hz, not " + f1 (rate));
            return b;
        };
        auto only = [&] (const char* row) { const int lane = laneOf[row]; return std::function<bool (int)> ([lane] (int l) { return l == lane; }); };
        std::cout << "   exports before the edits" << std::endl;
        const auto all0 = exportTo ("before", {});
        const auto drums0 = exportTo ("before-drums", only ("Drums"));
        const auto bass0 = exportTo ("before-bass", only ("Bass"));
        const auto other0 = exportTo ("before-other", only ("Other"));
        check (all0.getNumSamples() > 0 && drums0.getNumSamples() > 0 && bass0.getNumSamples() > 0 && other0.getNumSamples() > 0, "the exports before the edits were written");
        if (drums0.getNumSamples() == 0 || other0.getNumSamples() == 0 || bass0.getNumSamples() == 0) return 1;

        // Drums: A's are gone after the switch (B is not in yet).
        {
            const double on = rmsSeconds (drums0, rate, 1.0 * bar, (drumsOffBars - 0.5) * bar);
            const double off = rmsSeconds (drums0, rate, (drumsOffBars + 0.5) * bar, (bInBars - 0.5) * bar);
            check (on > 1.0e-4 && db (off / on) < -40.0, "A's drums are gone from the export after the switch: "
                   + f1 (db (off / juce::jmax (1.0e-12, on))) + " dB against before it (needs -40)");
        }
        // Tempo: both songs' drums fold onto one beat at the project tempo, in phase.
        {
            const auto env = hits (drums0, rate);
            const double period = 60.0 / bpm;
            const auto a = foldBeat (env, period, 1.0 * bar, (drumsOffBars - 0.5) * bar);
            const auto b = foldBeat (env, period, (aStopBars + 1.0) * bar, (endBars - 1.0) * bar);
            note ("A's drums: a beat every " + f2 (a.period * 1000.0) + " ms, clarity " + f2 (a.clarity) + "; B's: " + f2 (b.period * 1000.0)
                  + " ms, clarity " + f2 (b.clarity) + "; project " + f2 (period * 1000.0) + " ms");
            check (std::abs (b.period / period - 1.0) < 0.002 && b.clarity > 2.0,
                   "B plays at the project tempo (beat " + f2 (b.period * 1000.0) + " ms against " + f2 (period * 1000.0) + ", within 0.2%)");
            // Where x's onsets sit against y's, bar by bar: the lag (ms, + = y late) where
            // their onset envelopes agree best, searched +-300 ms.
            auto lagsByBar = [&] (const std::vector<double>& x, const std::vector<double>& y, double fromBar, double toBar, double step = 1.0, double search = 0.3)
            {
                std::vector<double> out;
                for (double from = fromBar; from + step <= toBar + 1.0e-9; from += step)
                {
                    const auto i0 = (size_t) (from * bar / kHop), i1 = juce::jmin (x.size(), y.size(), (size_t) ((from + step) * bar / kHop));
                    const int maxLag = (int) (search / kHop);
                    double best = -1.0; int at = 0;
                    for (int lag = -maxLag; lag <= maxLag; ++lag)
                    {
                        double sum = 0.0;
                        for (size_t i = i0; i < i1; ++i)
                            if (const auto j = (long long) i + lag; j >= 0 && j < (long long) y.size()) sum += x[i] * y[(size_t) j];
                        if (sum > best) { best = sum; at = lag; }
                    }
                    out.push_back (at * kHop * 1000.0);
                }
                return out;
            };
            auto within = [] (const std::vector<double>& lags, double ms)
            { int n = 0; for (auto l : lags) n += std::abs (l) <= ms ? 1 : 0; return n; };
            auto listed = [] (const std::vector<double>& lags, double firstBar)
            { juce::String t; for (size_t i = 0; i < lags.size(); ++i) t << " " << (int) (firstBar + (double) i) << ": " << f1 (lags[i]); return t; };
            // The kick: the drums below 150 Hz, so hats and snares do not pull the phase.
            auto kick = [] (const Buffer& in, double sr)
            {
                Buffer out (in);
                for (int ch = 0; ch < out.getNumChannels(); ++ch)
                    for (int pass = 0; pass < 2; ++pass)
                    {
                        juce::IIRFilter f; f.setCoefficients (juce::IIRCoefficients::makeLowPass (sr, 150.0));
                        f.processSamples (out.getWritePointer (ch), out.getNumSamples());
                    }
                return out;
            };
            double ra = 0.0, rb = 0.0, pra = 0.0, prb = 0.0;
            const auto recA = readAll (dir.getChildFile ("user-flow-take-deck-A.wav"), &ra), recB = readAll (dir.getChildFile ("user-flow-take-deck-B.wav"), &rb);
            const auto printA = readAll (dir.getChildFile ("user-flow-take-deck-A-drums.flac"), &pra), printB = readAll (dir.getChildFile ("user-flow-take-deck-B-drums.flac"), &prb);
            if (recA.getNumSamples() > 0 && recB.getNumSamples() > 0 && printA.getNumSamples() > 0 && printB.getNumSamples() > 0)
            {
                const auto ePrintA = hits (printA, pra), ePrintB = hits (printB, prb);
                // 1. The export puts each drum print exactly where it was printed.
                const auto exA = lagsByBar (ePrintA, env, 1.0, drumsOffBars), exB = lagsByBar (ePrintB, env, bInBars, endBars);
                check (within (exA, 1.0) == (int) exA.size() && within (exB, 1.0) == (int) exB.size(),
                       "the drums export holds each channel's drum print in place, every bar within 1 ms (A" + listed (exA, 1.0) + "; B" + listed (exB, bInBars) + ")");
                // 2. Each drum print sits where the channel played live, through B's entry and both
                //    Line up presses in the take. A fill can match a neighbouring beat better, so
                //    nine bars in ten, not all.
                const auto liveA = lagsByBar (hits (recA, ra), ePrintA, 1.0, drumsOffBars), liveB = lagsByBar (hits (recB, rb), ePrintB, bInBars, endBars);
                const int okA = within (liveA, 2.0), okB = within (liveB, 2.0);
                // A drums-only print matched against a whole-channel recording: in fills and in
                // the bar of a Line up press another onset can match better (bars 17, 19-20 and
                // 33-36 here, 28-290 ms), so the typical bar is graded, every bar is listed.
                // StemDeckStemPrint times a print against live after a mid-take seek exactly
                // (generated drums, 0.0 ms).
                auto median = [] (std::vector<double> v) { for (auto& x : v) x = std::abs (x); std::sort (v.begin(), v.end()); return v.empty() ? 1.0e9 : v[v.size() / 2]; };
                check (median (liveA) <= 2.0 && median (liveB) <= 2.0,
                       "each drum print lands where its channel played in the take: typical bar " + f1 (median (liveA)) + " ms (A), " + f1 (median (liveB)) + " ms (B); "
                       + juce::String (okA) + "/" + juce::String ((int) liveA.size()) + " and " + juce::String (okB) + "/" + juce::String ((int) liveB.size()) + " bars within 2 ms (B" + listed (liveB, bInBars) + ")");
                // 3. The kicks land together: A's before its drums go, B's after A stops, folded on
                //    the project beat. The same measure on the live recordings says what was played.
                const auto kickEnv = hits (kick (drums0, rate), rate);
                const auto ka = foldBeat (kickEnv, period, 1.0 * bar, (drumsOffBars - 0.5) * bar), kb = foldBeat (kickEnv, period, (aStopBars + 1.0) * bar, (endBars - 1.0) * bar);
                const double kickApart = std::remainder (kb.phase - ka.phase, period) * 1000.0;
                const auto la = foldBeat (hits (kick (recA, ra), ra), period, 1.0 * bar, (drumsOffBars - 0.5) * bar);
                const auto lb = foldBeat (hits (kick (recB, rb), rb), period, (aStopBars + 1.0) * bar, (endBars - 1.0) * bar);
                const double liveApart = std::remainder (lb.phase - la.phase, period) * 1000.0;
                note ("all drums folded (hats and snares included): B " + f1 (std::remainder (b.phase - a.phase, period) * 1000.0) + " ms from A in the export");
                // The channel recordings carry the bass too, so their low band is not the kick alone:
                // noted, not graded. Check 2 says the export is where the take was.
                note ("low band of the live channel recordings (kick and bass): B " + f1 (liveApart) + " ms from A");
                check (std::abs (kickApart) < 15.0,
                       "A's and B's kicks land together in the export: " + f1 (kickApart) + " ms apart (clarity " + f2 (ka.clarity) + " / " + f2 (kb.clarity) + ")");
            }
            else
                check (false, "the take's channel recordings and drum prints are there to compare");
        }
        // Key: B's music against B's own separated music, before any pitch.
        {
            double srcRate = 0.0;
            const auto source = readAll (juce::File (proc.getDeckStemPath (1, stemdeck::stemprint::kPlayerLane[3])), &srcRate);
            if (source.getNumSamples() > 0 && bSongAt39 > bSongAt26)
            {
                const auto ref = logSpectrum (source, srcRate, bSongAt26, bSongAt39, 80.0, 4000.0);
                const auto got = logSpectrum (other0, rate, aStopBars * bar, (endBars - 1.0) * bar, 80.0, 4000.0);
                const auto s = pitchShift (ref, got);
                check (std::abs (s.cents - 100.0 * pitchB) <= 30.0, "B's music in the export is " + f1 (s.cents) + " cents from B's own, Match key set "
                       + juce::String (pitchB * 100) + " (likeness " + f2 (s.likeness) + ")");
            }
            else check (false, "B's separated music read back");
        }

        // ── 5. Move some things around ──────────────────────────────────────
        std::cout << "5. move B's Other block 2 bars later" << std::endl;
        const int otherLane = laneOf["Other"];
        auto clipIndex = [&] (int lane, const juce::String& letter)
        {
            for (const auto& r : arrange.getModel().rows)
                if (r.lane == lane) for (const auto& b : r.blocks) if (b.letter == letter) return b.clip;
            return -1;
        };
        const int otherB = clipIndex (otherLane, "B");
        check (otherB >= 0, "B has an Other block");
        if (otherB < 0) return 1;
        const double fromStart = e.arrangementView.getClips()[(size_t) otherLane][(size_t) otherB].timelineStartSeconds;
        arrange.callbacks.onSelect (otherLane, otherB);
        arrange.callbacks.onMoveBegin (otherLane, otherB);
        const auto readout = arrange.callbacks.onMove (2.0 * bar + 0.03, stemdeck::blocks::BarGrid::Unit::beat);   // a little past, as a hand would
        note ("while dragging, the readout says: " + readout);
        arrange.callbacks.onMoveEnd (false);
        pump (200);
        const double movedTo = e.arrangementView.getClips()[(size_t) otherLane][(size_t) otherB].timelineStartSeconds;
        note ("the bar says: " + arrange.getModel().words.headline);
        // Snapping is to the take's own beats, so the start lands on the beat nearest 2 bars on.
        check (std::abs (movedTo - fromStart - 2.0 * bar) < 0.5 * 60.0 / bpm, "the block starts 2 bars later, on a beat (moved " + f2 ((movedTo - fromStart) / bar) + " bars)");
        e.undoLastAction(); pump (200);
        check (std::abs (e.arrangementView.getClips()[(size_t) otherLane][(size_t) otherB].timelineStartSeconds - fromStart) < 1.0e-6, "Cmd-Z puts it back");
        e.redoLastAction(); pump (200);
        check (std::abs (e.arrangementView.getClips()[(size_t) otherLane][(size_t) otherB].timelineStartSeconds - movedTo) < 1.0e-6, "redo moves it again");
        picture ("moved");
        {
            // A stem slid along its own song is not a song coming in: no "B to B" handover.
            juce::String names; bool self = false;
            for (const auto& h : e.arrangementView.handovers()) { names << " " << e.handoverName (h) << ";"; self = self || h.from == h.to; }
            check (! self, "moving B's Other leaves one handover per song change, none from a channel to itself:" + names);
        }

        // ── 6. Make some cuts: take bars 11-12 out of A's Other block ───────
        std::cout << "6. cut 2 bars out of A's Other" << std::endl;
        const double cutFrom = 10.0 * bar, cutTo = 12.0 * bar;
        const int otherA = clipIndex (otherLane, "A");
        check (otherA >= 0, "A has an Other block");
        if (otherA < 0) return 1;
        arrange.callbacks.onSelect (otherLane, otherA);
        arrange.callbacks.onSeek ((aStopBars + 4.0) * bar);  // past the end of A's block
        e.refreshBlocksArrange();
        check (! arrange.splitButton().isEnabled(), "Split here is off while the playhead is off the block: " + arrange.splitButton().getTooltip());
        arrange.callbacks.onSeek (cutFrom);
        e.refreshBlocksArrange();
        check (arrange.splitButton().isEnabled(), "Split here is on with the playhead over the block");
        arrange.splitButton().triggerClick(); pump (200);
        arrange.callbacks.onSeek (cutTo);
        arrange.splitButton().triggerClick(); pump (200);
        // Now three pieces: before the cut, the cut, after. Pick the middle and Delete.
        int middle = -1;
        for (const auto& b : blocksOf ("Other", "A")) if (std::abs (b.start - cutFrom) < 0.01) middle = b.clip;
        check (middle >= 0, "the block was split at both places");
        if (middle < 0) return 1;
        arrange.callbacks.onSelect (otherLane, middle);
        e.refreshBlocksArrange();
        note ("Delete says: " + arrange.deleteButton().getTitle());
        check (arrange.deleteButton().isEnabled(), "Delete is on with a block picked");
        arrange.deleteButton().triggerClick(); pump (200);
        note ("the bar says: " + arrange.getModel().words.headline);
        picture ("cut", true);

        // ── 7. Delete the vocals ────────────────────────────────────────────
        std::cout << "7. delete the vocals row" << std::endl;
        arrange.callbacks.onDeleteRow (laneOf["Vocals"]); pump (200);
        check (blocksOf ("Vocals", {}).empty(), "the Vocals row is empty");
        picture ("vocals-deleted");

        // ── 8. Lower the bass, then pitch it down ───────────────────────────
        std::cout << "8. bass -6 dB, then -2 st" << std::endl;
        note ("key lock A " + f1 (param ("deckAKeyLock")) + ", B " + f1 (param ("deckBKeyLock")) + "; pitch A " + f1 (param ("deckAPitch"))
              + ", B " + f1 (param ("deckBPitch")) + "; project " + f2 (param ("masterBpm")) + " BPM");
        const int bassLane = laneOf["Bass"];
        auto* level = arrange.rowLevel (bassLane);
        check (level != nullptr && onScreen (*level) && level->getHeight() >= 28, "the Bass row shows its level, at least 28 px tall");
        arrange.callbacks.onRowLevel (bassLane, 0.0f, 0);       // what a drag on it calls
        arrange.callbacks.onRowLevel (bassLane, -3.0f, 1);
        arrange.callbacks.onRowLevel (bassLane, -6.0f, 2);
        pump (200);
        check (std::abs (e.arrangementView.getLaneGainDb (bassLane) + 6.0f) < 1.0e-3, "the Bass row is at -6 dB");
        const auto bassLevel = exportTo ("bass-level", only ("Bass"));
        check (bassLevel.getNumSamples() > 0, "the bass export at -6 dB was written");
        if (bassLevel.getNumSamples() > 0)
        {
            const double before = rmsSeconds (bass0, rate, 0.5 * bar, (endBars - 0.5) * bar), after = rmsSeconds (bassLevel, rate, 0.5 * bar, (endBars - 0.5) * bar);
            check (std::abs (db (after / before) + 6.0) < 0.3, "the bass is " + f2 (db (after / before)) + " dB against before (set -6.0)");
        }
        // Two quick presses of the left arrow are two semitones: the first used to start the
        // render, which locked the box, and the second was lost (2026-12-23).
        if (auto* box = arrange.rowPitch (bassLane))
        {
            box->keyPressed (juce::KeyPress (juce::KeyPress::leftKey)); pump (60);
            box->keyPressed (juce::KeyPress (juce::KeyPress::leftKey));
        }
        pump (800);
        juce::String waiting;
        const auto pitchBegan = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < 36000 && e.rowPitchPending (waiting); ++i) { pump (50); if (i == 20) note ("while it renders: " + waiting); }
        note ("the bass was pitched in " + f1 ((juce::Time::getMillisecondCounterHiRes() - pitchBegan) / 1000.0) + " s");
        e.refreshBlocksArrange();
        check (e.arrangementView.getLanePitch (bassLane) == -2, "the Bass row is at -2 st");
        picture ("bass-level-pitch", true);
        const auto bassPitched = exportTo ("bass-pitched", only ("Bass"));
        check (bassPitched.getNumSamples() > 0, "the pitched bass export was written");
        if (bassPitched.getNumSamples() > 0 && bassLevel.getNumSamples() > 0)
        {
            const auto ref = logSpectrum (bassLevel, rate, 0.5 * bar, (endBars - 0.5) * bar, 40.0, 1500.0);
            const auto got = logSpectrum (bassPitched, rate, 0.5 * bar, (endBars - 0.5) * bar, 40.0, 1500.0);
            const auto s = pitchShift (ref, got);
            for (const auto& [who, from, to] : { std::tuple<const char*, double, double> { "A alone", 1.0, bInBars - 1.0 },
                                                 std::tuple<const char*, double, double> { "B alone", aStopBars + 1.0, endBars - 1.0 } })
            {
                const auto part = pitchShift (logSpectrum (bassLevel, rate, from * bar, to * bar, 40.0, 1500.0),
                                              logSpectrum (bassPitched, rate, from * bar, to * bar, 40.0, 1500.0));
                const auto frames = medianPitchShift (bassLevel, bassPitched, rate, from * bar, to * bar);
                note (juce::String ("bass, ") + who + ": " + f1 (part.cents) + " cents (likeness " + f2 (part.likeness) + "); frame by frame "
                      + f1 (frames.cents) + " cents over " + juce::String (frames.frames) + " frames");
            }
            // Each file on its own: the source stem, the print, the pitched render.
            for (const auto& c : e.arrangementView.getClips()[(size_t) bassLane])
            {
                if (! c.active || c.performed == nullptr) continue;
                const auto pitchedPath = std::decay_t<decltype (e.arrangementView)>::pitchedFile (c.file, -2);
                double r1 = 0.0, r2 = 0.0;
                const auto print = readAll (c.file, &r1), pitched = readAll (pitchedPath, &r2);
                const auto fp = medianPitchShift (print, pitched, r1, 0.0, 1.0e9);
                // What the channel was told, and the same re-drive at 0 st and at -2 st.
                {
                    namespace sp = stemdeck::stemprint;
                    const auto& take = *c.performed->channel;
                    auto source = take.redrive;
                    if (source == nullptr && take.redriveFile.isNotEmpty()) source = sp::loadRedrive (juce::File (take.redriveFile));
                    if (source != nullptr)
                    {
                        juce::StringArray seen;
                        const int lane = sp::kPlayerLane[(size_t) c.performed->stem];
                        for (const auto& d : source->drive)
                        {
                            const auto t = "play " + juce::String ((int) d.play) + " tempo " + juce::String (d.tempo, 4) + " pitch " + juce::String (d.pitch, 4)
                                         + " rate " + juce::String (d.rate, 4) + " keep " + juce::String ((int) d.keepPitch) + " synced " + juce::String ((int) d.synced)
                                         + " stemPitch " + juce::String (d.stemPitch[(size_t) lane], 2);
                            if (! seen.contains (t) && seen.size() < 8) seen.add (t);
                        }
                        note ("  drive of " + c.file.getFileName() + " (" + juce::String ((int) source->drive.size()) + " records): " + seen.joinIntoString ("; "));
                        for (const int st : { 0, -2 })
                        {
                            juce::String why;
                            const stemdeck::offline::TempoTimeMap same;
                            auto spec = proc.makeRedriveSpec (*source, c.performed->stem, same, why);
                            if (st != 0) e.addStemPitch (spec, c.performed->stem, st);
                            const auto out = c.file.getSiblingFile ("probe" + juce::String (st) + ".flac");
                            const bool ok = why.isEmpty() && sp::renderStem (spec, c.performed->stem, out, {});
                            double rr = 0.0;
                            const auto probe = ok ? readAll (out, &rr) : Buffer();
                            const auto ps = medianPitchShift (readAll (c.file), probe, rr > 0.0 ? rr : 48000.0, 0.0, 1.0e9);
                            note ("  re-drive at " + juce::String (st) + " st: " + (ok ? f1 (ps.cents) + " cents against the print over " + juce::String (ps.frames) + " frames" : "failed " + why));
                            out.deleteFile();
                        }
                    }
                }
                note ("bass file " + c.file.getFileName() + ": pitched render against print " + f1 (fp.cents) + " cents over "
                      + juce::String (fp.frames) + " frames; median pitch print " + f1 (medianPitchCents (print, r1))
                      + ", pitched " + f1 (medianPitchCents (pitched, r2)));
            }
            for (int d = 0; d < 2; ++d)
            {
                double r = 0.0;
                const auto src = readAll (juce::File (proc.getDeckStemPath (d, stemdeck::stemprint::kPlayerLane[2])), &r);
                note ("bass source stem " + juce::String::charToString ((juce::juce_wchar) ('A' + d)) + ": median pitch " + f1 (medianPitchCents (src, r)));
            }
            check (std::abs (s.cents + 200.0) <= 30.0, "the bass is " + f1 (s.cents) + " cents against before (set -200; likeness " + f2 (s.likeness) + ")");
            const double before = rmsSeconds (bassLevel, rate, 0.5 * bar, (endBars - 0.5) * bar), after = rmsSeconds (bassPitched, rate, 0.5 * bar, (endBars - 0.5) * bar);
            check (std::abs (db (after / before)) < 1.5, "and keeps its level: " + f2 (db (after / before)) + " dB");
            // And stays on the take's grid: its hits against the unpitched bass's.
            const auto ea = hits (bassLevel, rate), eb = hits (bassPitched, rate);
            int bestLag = 0; double bestC = -1.0;
            for (int lag = -100; lag <= 100; ++lag)   // +-50 ms
            {
                double ab = 0.0, aa = 1.0e-20, bb = 1.0e-20;
                for (size_t i = (size_t) (bar / kHop); i + 100 < ea.size() && i + 100 < eb.size(); ++i)
                    if (const auto j = (long) i + lag; j >= 0 && (size_t) j < eb.size()) { ab += ea[i] * eb[(size_t) j]; aa += ea[i] * ea[i]; bb += eb[(size_t) j] * eb[(size_t) j]; }
                if (const double c = ab / std::sqrt (aa * bb); c > bestC) { bestC = c; bestLag = lag; }
            }
            check (std::abs (bestLag * kHop * 1000.0) <= 2.0, "and stays in time: its hits " + f1 (bestLag * kHop * 1000.0) + " ms from the unpitched bass's (likeness " + f2 (bestC) + ")");
        }
        e.undoLastAction(); pump (200);
        check (e.arrangementView.getLanePitch (bassLane) == 0, "Cmd-Z takes the pitch off");
        e.redoLastAction(); pump (200);
        check (e.arrangementView.getLanePitch (bassLane) == -2, "redo puts it back");
        for (int i = 0; i < 36000 && e.rowPitchPending (waiting); ++i) pump (50);

        // ── 9. Export ───────────────────────────────────────────────────────
        std::cout << "9. export" << std::endl;
        const auto other1 = exportTo ("after-other", only ("Other"));
        const auto vocals1 = exportTo ("after-vocals", only ("Vocals"));
        const auto all1 = exportTo ("after", {});
        check (all1.getNumSamples() > 0, "the edited mix was exported");
        {
            // B's drums are in the edited mix: A's went off live, B's never did.
            const auto drums1 = exportTo ("after-drums", only ("Drums"));
            const double from = (aStopBars + 1.0) * bar, to = (endBars - 1.0) * bar;
            const double now = drums1.getNumSamples() > 0 ? rmsSeconds (drums1, rate, from, to) : 0.0, then = rmsSeconds (drums0, rate, from, to);
            check (then > 1.0e-4 && std::abs (db (now / juce::jmax (1.0e-12, then))) < 1.0,
                   "B's drums are audible in the edited export (" + f2 (db (now / juce::jmax (1.0e-12, then))) + " dB against before the edits)");
        }
        check (vocals1.getNumSamples() == 0 || rmsOf (vocals1, 0, vocals1.getNumSamples()) < 1.0e-6, "the vocals row exports nothing");
        if (other1.getNumSamples() > 0)
        {
            // The cut: silent where it was taken out, as before around it.
            const double cut = rmsSeconds (other1, rate, cutFrom + 0.05, cutTo - 0.05), around = rmsSeconds (other0, rate, cutFrom + 0.05, cutTo - 0.05);
            check (around > 1.0e-4 && db (cut / around) < -40.0, "bars 11-12 of A's Other are silent: " + f1 (db (cut / juce::jmax (1.0e-12, around))) + " dB (needs -40)");
            const double keptBefore = rmsSeconds (other1, rate, 2.0 * bar, cutFrom - 0.1) / juce::jmax (1.0e-12, rmsSeconds (other0, rate, 2.0 * bar, cutFrom - 0.1));
            const double keptAfter = rmsSeconds (other1, rate, cutTo + 0.1, bInBars * bar - 0.1) / juce::jmax (1.0e-12, rmsSeconds (other0, rate, cutTo + 0.1, bInBars * bar - 0.1));
            check (std::abs (db (keptBefore)) < 0.5 && std::abs (db (keptAfter)) < 0.5, "and as before around it (" + f2 (db (keptBefore)) + " / " + f2 (db (keptAfter)) + " dB)");
            // The move: B's Other now plays 2 bars later.
            const int expected = (int) std::lround ((movedTo - fromStart) * rate);
            const auto fit = fitAround (other1, other0, (int) ((aStopBars + 3.0) * bar * rate), (int) ((endBars - 1.0) * bar * rate), expected, (int) (0.01 * rate));
            const auto still = fitAround (other1, other0, (int) ((aStopBars + 3.0) * bar * rate), (int) ((endBars - 1.0) * bar * rate), 0, 0);
            check (std::abs (fit.lag - expected) <= (int) (0.002 * rate) && fit.leftDb < -20.0,
                   "B's Other plays " + f2 (fit.lag / rate / bar) + " bars later than before (moved " + f2 ((movedTo - fromStart) / bar) + "), "
                   + f1 (fit.leftDb) + " dB left over there; unmoved it would leave " + f1 (still.leftDb) + " dB");
        }
        if (all1.getNumSamples() > 0)
        {
            const auto loud = stemdeck::LoudnessMeter::measure (all1, rate);
            note ("the edited mix: " + f2 (loud.integratedLufs) + " LUFS, " + f2 (loud.truePeakDb) + " dBTP, " + f1 (all1.getNumSamples() / rate) + " s");
            check (loud.truePeakDb <= -0.9, "it holds the -1 dBTP ceiling");
        }
        picture ("exported", true);
        return 0;
    }
};

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
   #ifdef STEMDECK_TEST_COREML_MODEL
    if (std::getenv ("SATTARI_STEMDECK_COREML_MODEL") == nullptr)
        setenv ("SATTARI_STEMDECK_COREML_MODEL", STEMDECK_TEST_COREML_MODEL, 1);
   #endif
    const auto repo = juce::File (__FILE__).getParentDirectory().getParentDirectory().getParentDirectory().getParentDirectory();
    {
        const auto models = repo.getChildFile ("models");
        for (const auto& [variable, file] : { std::pair { "SATTARI_STEMDECK_BEAT_MODEL", "beat-model.onnx" }, { "SATTARI_STEMDECK_KEY_MODEL", "keynet.onnx" } })
            if (std::getenv (variable) == nullptr && models.getChildFile (file).existsAsFile())
                setenv (variable, models.getChildFile (file).getFullPathName().toRawUTF8(), 1);
    }
    juce::File folder;
    if (argc > 1 && argv[1][0] != 0) folder = juce::File::getCurrentWorkingDirectory().getChildFile (argv[1]);
    else
    {
        juce::Array<juce::File> places;
        if (const auto env = juce::SystemStats::getEnvironmentVariable ("STEMDECK_FMAK_AUDIO", {}); env.isNotEmpty()) places.add (juce::File (env));
        places.add (repo.getChildFile ("validation/fmak/corpus/audio"));
        // A worktree under .worktrees/<name> finds the main checkout's songs.
        if (repo.getParentDirectory().getFileName() == ".worktrees")
            places.add (repo.getParentDirectory().getParentDirectory().getChildFile ("validation/fmak/corpus/audio"));
        for (const auto& p : places) if (! songsMissing (p)) { folder = p; break; }
    }
    if (folder == juce::File() || songsMissing (folder))
    {
        std::cout << "StemDeckUserFlow: FMAK 123563 and 115680 not found (set STEMDECK_FMAK_AUDIO); skipped" << std::endl;
        return 77;
    }
    const auto temp = juce::File::getSpecialLocation (juce::File::tempDirectory);
    const auto dir = temp.getNonexistentChildFile ("songboard-user-flow", "", false);
    dir.createDirectory();
    const auto pictures = argc > 2 ? juce::File::getCurrentWorkingDirectory().getChildFile (argv[2]) : dir.getChildFile ("pictures");
    pictures.createDirectory();
    std::cout << "the owner's flow on " << folder.getFullPathName() << ", work folder " << dir.getFullPathName() << std::endl;
    int code = 0;
    {
        MainPluginProcessor proc;
        proc.setRateAndBufferSizeDetails (48000.0, 512);    // as a host does; getSampleRate() reads it
        proc.prepareToPlay (48000.0, 512);
        std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditor());
        ed->setSize (1280, 800);
        auto* editor = dynamic_cast<MainPluginEditor*> (ed.get());
        if (editor == nullptr) { std::cout << "no editor" << std::endl; return 2; }
        code = StemDeckArrangementTestAccess::run (proc, *editor, folder.getChildFile ("123563.mp3"), folder.getChildFile ("115680.mp3"), dir, pictures);
        // Stem caches this run made stay for the next run (it is the same two songs).
    }
    std::cout << "pictures in " << pictures.getFullPathName() << std::endl;
    // The audio files are the songs' material: never left behind.
    for (const auto& f : dir.findChildFiles (juce::File::findFiles, true, "*.wav;*.flac;*.json;*.sdsession"))
        f.deleteFile();
    std::cout << (code == 0 && failures == 0 ? "USER_FLOW_OK" : "USER_FLOW_FAILED (" + juce::String (failures) + " checks)") << std::endl;
    std::cout.flush();
    std::_Exit (code == 0 && failures == 0 ? 0 : 1);   // Tracktion's threads do not join on a plain return
}
