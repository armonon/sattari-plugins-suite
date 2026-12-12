// Sound check on real, full-length songs. Nothing here is a listening test: it
// measures how far each stage moves the audio from what it was given.
//   StemDeckSoundCheck <folder of songs> [max songs]
// Songs are read from disk and never written.
#include "MainPluginProcessor.h"
#include "Interpolation.h"
#include "OutputLimiter.h"
#include "MasterLimiter.h"
#include "LoudnessMeter.h"
#include <cmath>
#include <iostream>
#include <numeric>

namespace
{
constexpr int kBlock = 512;
using Buffer = juce::AudioBuffer<float>;
double db (double ratio) { return 20.0 * std::log10 (ratio + 1.0e-12); }
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
void set (MainPluginProcessor& p, const juce::String& id, float v)
{
    auto* q = p.parameters().getParameter (id);
    if (q == nullptr) { std::cerr << "no parameter " << id << "\n"; std::exit (2); }
    q->setValueNotifyingHost (q->convertTo0to1 (v));
}
double energy (const Buffer& b, int from, int n) { double e = 0; for (int c = 0; c < 2; ++c) for (int i = 0; i < n; ++i) { const double v = b.getSample (c, from + i); e += v * v; } return e; }

// Play one whole song through the real processor, everything at its default.
Buffer play (const juce::File& song, double rate, juce::int64 length, float trimDb, bool keyLock, float bpmRatio = 1.0f)
{
    MainPluginProcessor p;
    p.prepareToPlay (rate, kBlock);
    p.loadDeckFileAsync (0, song, {});
    for (int i = 0; i < 1500 && p.getDeckPath (0) != song.getFullPathName(); ++i) pump (10);
    set (p, "beatSync", 0.0f); set (p, "hostSync", 0.0f); set (p, "deckASync", 0.0f);
    set (p, "deckAKeyLock", keyLock ? 1.0f : 0.0f); set (p, "deckAVolume", trimDb);
    set (p, "crossfader", 0.0f);
    juce::ignoreUnused (bpmRatio);
    pump (30);
    p.setNonRealtime (true);
    // The processor reports its delay (the master limiter looks ahead); take it off
    // so the output lines up with the file the way a host would line it up.
    const int latency = p.getLatencySamples();
    Buffer out (2, (int) length + latency); Buffer block (2, kBlock); juce::MidiBuffer midi;
    for (int i = 0; i < 200; ++i) { block.clear(); p.processBlock (block, midi); }
    set (p, "deckAPlay", 1.0f);
    for (int at = 0; at < out.getNumSamples(); at += kBlock)
    {
        block.clear(); p.processBlock (block, midi);
        const int n = juce::jmin (kBlock, out.getNumSamples() - at);
        for (int c = 0; c < 2; ++c) out.copyFrom (c, at, block, c, 0, n);
        if ((at / kBlock) % 256 == 0) p.serviceDeferredActions();
    }
    Buffer aligned (2, (int) length);
    for (int c = 0; c < 2; ++c) aligned.copyFrom (c, 0, out, c, latency, (int) length);
    return aligned;
}

struct Fit { double residualDb = 0, gainDb = 0; int lag = 0; };
// Best gain and whole-sample lag, then what is left over.
Fit compare (const Buffer& reference, const Buffer& got)
{
    const int n = juce::jmin (reference.getNumSamples(), got.getNumSamples());
    const int mid = n / 3, span = juce::jmin (48000, n / 4);
    double best = -1.0; Fit f;
    for (int lag = -64; lag <= 64; ++lag)
    {
        double xy = 0; for (int i = 0; i < span; ++i) xy += (double) reference.getSample (0, mid + i) * got.getSample (0, mid + i + lag);
        if (xy > best) { best = xy; f.lag = lag; }
    }
    const int from = 4800, count = n - 9600;
    double xy = 0, xx = 1e-12;
    for (int c = 0; c < 2; ++c) for (int i = from; i < from + count; ++i) { const double x = reference.getSample (c, i), y = got.getSample (c, i + f.lag); xy += x * y; xx += x * x; }
    const double g = xy / xx; double e = 0;
    for (int c = 0; c < 2; ++c) for (int i = from; i < from + count; ++i) { const double d = got.getSample (c, i + f.lag) - g * reference.getSample (c, i); e += d * d; }
    f.gainDb = db (g); f.residualDb = 10.0 * std::log10 (e / (g * g * xx) + 1e-16);
    return f;
}

// A long, slow, accurate resampler to hold the live one against.
Buffer careful (const Buffer& in, double ratio, int outLength)
{
    constexpr int half = 64; constexpr int phases = 4096;
    const double cut = juce::jmin (1.0, 1.0 / ratio) * 0.97;
    std::vector<double> t ((size_t) (half * phases + 2));
    auto bessel = [] (double x) { double s = 1, k = 1; for (int i = 1; i < 40; ++i) { k *= (x / 2) / i; s += k * k; } return s; };
    for (size_t i = 0; i < t.size(); ++i)
    {
        const double x = (double) i / phases, px = juce::MathConstants<double>::pi * x * cut, w = x / half;
        t[i] = (i == 0 ? 1.0 : std::sin (px) / px) * cut * (w < 1 ? bessel (10.0 * std::sqrt (1 - w * w)) / bessel (10.0) : 0.0);
    }
    Buffer out (2, outLength); out.clear();
    for (int c = 0; c < 2; ++c)
    {
        const auto* d = in.getReadPointer (c); const int n = in.getNumSamples();
        for (int i = 0; i < outLength; ++i)
        {
            const double pos = i * ratio; const auto k0 = (juce::int64) std::floor (pos); double a = 0;
            for (juce::int64 k = k0 - half + 1; k <= k0 + half; ++k)
                if (k >= 0 && k < n) { const double u = std::abs (pos - (double) k) * phases; const auto j = (size_t) u; const double fr = u - (double) j; if (j + 1 < t.size()) a += d[k] * (t[j] + fr * (t[j + 1] - t[j])); }
            out.setSample (c, i, (float) a);
        }
    }
    return out;
}

// The limiter that shipped until 2026-12-10, kept here so the two can be compared.
void previousLimiter (Buffer& b, float ceilingDb)
{
    const float ceiling = juce::Decibels::decibelsToGain (ceilingDb); float env = 1.0f;
    for (int i = 0; i < b.getNumSamples(); ++i)
    {
        const float peak = juce::jmax (std::abs (b.getSample (0, i)), std::abs (b.getSample (1, i)));
        const float target = peak > ceiling ? ceiling / (peak + 1.0e-9f) : 1.0f;
        env = target < env ? target : env + 0.002f * (1.0f - env);
        for (int c = 0; c < 2; ++c) b.setSample (c, i, juce::jlimit (-ceiling, ceiling, b.getSample (c, i) * env));
    }
}
// Distortion from gain that moves faster than music does: the part of (out - in x slow
// gain) left when the slow gain is out/in smoothed to 10 Hz, relative to the output.
double fastGain (const Buffer& in, const Buffer& out, double rate)
{
    const int n = in.getNumSamples();
    std::vector<double> g ((size_t) n, 1.0); double last = 1.0;
    for (int i = 0; i < n; ++i)
    {
        const int c = std::abs (in.getSample (0, i)) > std::abs (in.getSample (1, i)) ? 0 : 1; const double x = in.getSample (c, i);
        if (std::abs (x) > 1.0e-4) last = out.getSample (c, i) / x;
        g[(size_t) i] = last;
    }
    const double a = 1.0 - std::exp (-2.0 * juce::MathConstants<double>::pi * 10.0 / rate);
    auto slow = g; double s = 1.0;
    for (int i = 0; i < n; ++i) slow[(size_t) i] = s += a * (slow[(size_t) i] - s);
    for (int i = n; --i >= 0;)  slow[(size_t) i] = s += a * (slow[(size_t) i] - s);
    double e = 0, p = 1e-12;
    for (int c = 0; c < 2; ++c) for (int i = 0; i < n; ++i) { const double y = out.getSample (c, i), d = y - in.getSample (c, i) * slow[(size_t) i]; e += d * d; p += y * y; }
    return 10.0 * std::log10 (e / p + 1e-16);
}
// Over the ceiling, counted the way a converter sees it: 4x oversampled true peak.
struct Overs { double truePeakDb = -300; juce::int64 samples = 0, truePeakOvers = 0; };
Overs overs (const Buffer& b, float ceilingDb)
{
    const float ceiling = juce::Decibels::decibelsToGain (ceilingDb) * 1.0012f;   // 0.01 dB of rounding room
    Overs o; float tpMax = 0;
    for (int c = 0; c < 2; ++c)
    {
        stemdeck::TruePeakOversampler tp;
        for (int i = 0; i < b.getNumSamples() + stemdeck::TruePeakOversampler::kLatency; ++i)
        {
            const float x = i < b.getNumSamples() ? b.getSample (c, i) : 0.0f;
            if (std::abs (x) > ceiling) ++o.samples;
            const float v = tp.push (x); tpMax = juce::jmax (tpMax, v);
            if (v > ceiling) ++o.truePeakOvers;
        }
    }
    o.truePeakDb = db (tpMax);
    return o;
}
struct Stats { std::vector<double> v; void add (double x) { v.push_back (x); }
    void print (const char* what, const char* unit) { if (v.empty()) return; std::sort (v.begin(), v.end());
        std::cout << "  " << what << ": typical " << juce::String (v[v.size() / 2], 1) << unit << ", worst " << juce::String (v.back(), 1) << unit << " (" << v.size() << " songs)\n"; } };
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 2) { std::cerr << "folder?\n"; return 2; }
    auto songs = juce::File (argv[1]).findChildFiles (juce::File::findFiles, true, "*.mp3;*.wav;*.flac;*.aif*");
    songs.sort();
    const int most = argc > 2 ? juce::String (argv[2]).getIntValue() : songs.size();
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    Stats through, gain, resampled, kernel, oldLimit, newLimit, fitted; Buffer previousSong; double minutes = 0;
    Stats lookLimit, tpOld, tpMid, tpNew, oversOld, oversMid, oversNew, tpOversOld, tpOversMid, tpOversNew, levelNew, mixTp;
    juce::int64 guardClips = 0;
    for (int s = 0; s < juce::jmin (most, songs.size()); ++s)
    {
        std::unique_ptr<juce::AudioFormatReader> r (formats.createReaderFor (songs[s]));
        if (r == nullptr || r->lengthInSamples < 480000) continue;
        Buffer song (2, (int) r->lengthInSamples); r->read (&song, 0, song.getNumSamples(), 0, true, true);
        const double rate = r->sampleRate; minutes += song.getNumSamples() / rate / 60.0;

        // 1. Untouched: every control at its default, 12 dB down so the limiter has no part in it.
        const auto same = compare (song, play (songs[s], rate, song.getNumSamples(), -12.0f, false));
        through.add (same.residualDb); gain.add (std::abs (same.gainDb + 12.0));

        // 2. The same song in a session at another sample rate.
        const double other = rate > 46000.0 ? 44100.0 : 48000.0, ratio = rate / other;
        const int length = (int) (song.getNumSamples() / ratio);
        const auto ideal = careful (song, ratio, length);
        const auto conv = compare (ideal, play (songs[s], other, length, -12.0f, false));
        resampled.add (conv.residualDb);
        Buffer direct (2, length);
        for (int c = 0; c < 2; ++c) for (int i = 0; i < length; ++i) direct.setSample (c, i, stemdeck::readSinc (song, c, i * ratio));
        kernel.add (compare (ideal, direct).residualDb);

        // 3. Two finished songs at full level into the limiter: every blend does this.
        if (previousSong.getNumSamples() > 0)
        {
            const int n = juce::jmin (song.getNumSamples(), previousSong.getNumSamples());
            Buffer mix (2, n); for (int c = 0; c < 2; ++c) { mix.copyFrom (c, 0, song, c, 0, n); mix.addFrom (c, 0, previousSong, c, 0, n); }
            Buffer a (mix), b (mix), c (mix);
            previousLimiter (a, -1.0f);
            OutputLimiter limiter; limiter.prepare (rate); limiter.process (b, -1.0f);
            // The lookahead limiter, run in the app's own block size, then shifted back
            // by its latency so it can be compared sample for sample.
            MasterLimiter look; look.prepare (rate);
            const int L = look.getLatencySamples();
            Buffer padded (2, n + L); padded.clear();
            for (int ch = 0; ch < 2; ++ch) padded.copyFrom (ch, 0, mix, ch, 0, n);
            for (int at = 0; at < n + L; at += kBlock)
            {
                Buffer view (padded.getArrayOfWritePointers(), 2, at, juce::jmin (kBlock, n + L - at));
                look.process (view, -1.0f);
            }
            for (int ch = 0; ch < 2; ++ch) c.copyFrom (ch, 0, padded, ch, L, n);
            guardClips += look.clippedSamples();
            oldLimit.add (fastGain (mix, a, rate)); newLimit.add (fastGain (mix, b, rate)); lookLimit.add (fastGain (mix, c, rate));
            fitted.add (10.0 * std::log10 (energy (b, 0, n) / energy (a, 0, n)));
            levelNew.add (10.0 * std::log10 (energy (c, 0, n) / energy (b, 0, n)));
            const auto oa = overs (a, -1.0f), ob = overs (b, -1.0f), oc = overs (c, -1.0f);
            mixTp.add (overs (mix, -1.0f).truePeakDb);
            tpOld.add (oa.truePeakDb); tpMid.add (ob.truePeakDb); tpNew.add (oc.truePeakDb);
            oversOld.add ((double) oa.samples); oversMid.add ((double) ob.samples); oversNew.add ((double) oc.samples);
            tpOversOld.add ((double) oa.truePeakOvers); tpOversMid.add ((double) ob.truePeakOvers); tpOversNew.add ((double) oc.truePeakOvers);
            if (b.getMagnitude (0, n) > juce::Decibels::decibelsToGain (-1.0f) + 1.0e-6f) { std::cerr << "limiter let a peak through\n"; return 1; }
        }
        previousSong = std::move (song);
        std::cout << songs[s].getFileNameWithoutExtension() << "  " << (int) rate << " Hz  untouched " << juce::String (same.residualDb, 1) << " dB, level off by "
                  << juce::String (gain.v.back(), 3) << " dB, converted " << juce::String (conv.residualDb, 1) << " dB (kernel alone " << juce::String (kernel.v.back(), 1) << ")"
                  << (oldLimit.v.empty() ? juce::String() : ", limiter " + juce::String (oldLimit.v.back(), 1) + " -> " + juce::String (newLimit.v.back(), 1)
                                                            + " -> lookahead " + juce::String (lookLimit.v.back(), 1) + " dB, true peak "
                                                            + juce::String (tpMid.v.back(), 2) + " -> " + juce::String (tpNew.v.back(), 2) + " dBTP")
                  << std::endl;
    }
    std::cout << juce::String (minutes, 0) << " minutes of real music\n";
    through.print ("untouched playback, difference from the file", " dB");
    gain.print ("untouched playback, level error", " dB");
    resampled.print ("playback at another sample rate, difference from ideal", " dB");
    oldLimit.print ("two songs into the old limiter, fast gain movement", " dB");
    newLimit.print ("two songs into the 2026-12-10 limiter, fast gain movement", " dB");
    lookLimit.print ("two songs into the lookahead limiter, fast gain movement", " dB");
    mixTp.print ("two songs summed, before any limiter, true peak", " dBTP");
    tpOld.print ("true peak out of the oldest limiter (ceiling -1)", " dBTP");
    tpMid.print ("true peak out of the 2026-12-10 limiter (ceiling -1)", " dBTP");
    tpNew.print ("true peak out of the lookahead limiter (ceiling -1)", " dBTP");
    oversOld.print ("samples over -1 dBFS, oldest limiter", "");
    oversMid.print ("samples over -1 dBFS, 2026-12-10 limiter", "");
    oversNew.print ("samples over -1 dBFS, lookahead limiter", "");
    tpOversOld.print ("4x points over -1 dBTP, oldest limiter", "");
    tpOversMid.print ("4x points over -1 dBTP, 2026-12-10 limiter", "");
    tpOversNew.print ("4x points over -1 dBTP, lookahead limiter", "");
    levelNew.print ("lookahead limiter level against 2026-12-10 limiter", " dB");
    std::cout << "  lookahead limiter guard clip acted on " << guardClips << " samples in total\n";
    return 0;
}
