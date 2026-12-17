// Separation check on real multitrack music with true stems (MUSDB18-HQ layout:
// <root>/<track>/{mixture,drums,bass,other,vocals}.wav). Run by hand, not in CI:
// it needs the songs, and a full pass takes hours.
//
//   StemDeckSeparationCheck <musdb root> <rows.tsv> [options]
//     --paths onnx,stream,rtss,rtss-ap,demucs,scnet   which separators to run (default: all but rtss-ap)
//     --tracks N         only the first N tracks by name
//     --shard i/n        take every n-th track starting at i (run shards in parallel)
//     --work <dir>       where separator output goes (default <root>/../work)
//     --scnet-cli <bin> --scnet-model <dir.mlmodelc>   the native SCNet path, run as its CLI
//     --stream-playhead <0..1>   where the progressive pass starts (default 0.5)
//   StemDeckSeparationCheck --summarise <report.txt> <rows.tsv>...
//
// Every path is driven through the code the app uses for it:
//   onnx    StemProvider::runNeuralSeparation   (one-shot, overlap-add; WAVs it writes are read back)
//   stream  StemProvider::runNeuralSeparationStreaming (playhead-first; its cache WAVs are read back)
//   rtss    RealTimeStemSeparator in 512-sample blocks (the live split)
//   rtss-ap same output, graded against allpassed references (see allpassReferences)
//   demucs  StemProvider::runSeparatorCommand with the command the app auto-detects
//   scnet   the Core ML SCNet engine through tools/scnet_native's CLI (same Swift sources)
//
// SDR is BSS Eval v4 as museval computes it for MUSDB: 1 s frames, no hop overlap,
// a frame counted only when no reference and no estimate of the four is silent in
// it, track score = median over frames. In v4 image mode the SDR of a frame reduces
// exactly to 10 log10(|ref|^2 / |est - ref|^2) (museval's s_true is the reference
// itself and the three error terms add back to est - ref), so that is what is
// computed. Published tables then take the median over tracks.
#include "StemProvider.h"
#include "RealTimeStemSeparator.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <sstream>
#include <thread>
#include <mutex>
#include <atomic>

namespace
{
using Buffer = juce::AudioBuffer<float>;
constexpr int kStems = 4;
const char* kStemNames[kStems] = { "drums", "bass", "other", "vocals" };   // MUSDB names
const char* kOurFiles[kStems]  = { "drums.wav", "bass.wav", "music.wav", "vocals.wav" };

struct Track
{
    juce::String name;
    juce::File mixtureFile;
    Buffer mixture;
    std::array<Buffer, kStems> refs;
    double rate = 44100.0;
    int length = 0;
};

bool readWav (const juce::File& f, Buffer& out, double& rate, int expectLength = -1)
{
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
    if (r == nullptr || r->lengthInSamples <= 0) return false;
    rate = r->sampleRate;
    const int n = (int) r->lengthInSamples;
    out.setSize (2, expectLength > 0 ? expectLength : n);
    out.clear();
    const int take = expectLength > 0 ? juce::jmin (n, expectLength) : n;
    Buffer tmp (2, take);
    if (! r->read (&tmp, 0, take, 0, true, true)) return false;
    for (int c = 0; c < 2; ++c) out.copyFrom (c, 0, tmp, r->numChannels > 1 ? c : 0, 0, take);
    return true;
}

bool loadTrack (const juce::File& dir, Track& t)
{
    t.name = dir.getFileName();
    t.mixtureFile = dir.getChildFile ("mixture.wav");
    if (! readWav (t.mixtureFile, t.mixture, t.rate)) return false;
    t.length = t.mixture.getNumSamples();
    for (int s = 0; s < kStems; ++s)
    {
        double r = 0;
        if (! readWav (dir.getChildFile (juce::String (kStemNames[s]) + ".wav"), t.refs[(size_t) s], r, t.length)) return false;
        if (r != t.rate) return false;
    }
    return true;
}

double energy (const Buffer& b, int from, int n)
{
    double e = 0;
    for (int c = 0; c < 2; ++c)
    {
        const float* p = b.getReadPointer (c, from);
        for (int i = 0; i < n; ++i) e += (double) p[i] * p[i];
    }
    return e;
}

double errEnergy (const Buffer& est, const Buffer& ref, int from, int n)
{
    double e = 0;
    for (int c = 0; c < 2; ++c)
    {
        const float* a = est.getReadPointer (c, from); const float* b = ref.getReadPointer (c, from);
        for (int i = 0; i < n; ++i) { const double d = (double) a[i] - b[i]; e += d * d; }
    }
    return e;
}

double dot (const Buffer& a, const Buffer& b)
{
    double e = 0;
    for (int c = 0; c < 2; ++c)
    {
        const float* x = a.getReadPointer (c); const float* y = b.getReadPointer (c);
        for (int i = 0; i < a.getNumSamples(); ++i) e += (double) x[i] * y[i];
    }
    return e;
}

double dbRatio (double num, double den) { return 10.0 * std::log10 ((num + 1.0e-20) / (den + 1.0e-20)); }

double median (std::vector<double> v)
{
    v.erase (std::remove_if (v.begin(), v.end(), [] (double x) { return ! std::isfinite (x); }), v.end());
    if (v.empty()) return std::nan ("");
    std::sort (v.begin(), v.end());
    const size_t m = v.size() / 2;
    return v.size() % 2 ? v[m] : 0.5 * (v[m - 1] + v[m]);
}

// museval v4 per-frame SDR, median over valid frames, for all four stems at once.
std::array<double, kStems> musevalSdr (const std::array<Buffer, kStems>& est, const std::array<Buffer, kStems>& ref, double rate)
{
    const int win = (int) std::lround (rate), len = ref[0].getNumSamples();
    std::array<std::vector<double>, kStems> frames;
    for (int at = 0; at + win <= len; at += win)   // museval drops the trailing partial frame
    {
        bool silent = false;
        for (int s = 0; s < kStems && ! silent; ++s)
            silent = energy (ref[(size_t) s], at, win) == 0.0 || energy (est[(size_t) s], at, win) == 0.0;
        for (int s = 0; s < kStems; ++s)
        {
            if (silent) { frames[(size_t) s].push_back (std::nan ("")); continue; }
            const double num = energy (ref[(size_t) s], at, win);
            const double den = errEnergy (est[(size_t) s], ref[(size_t) s], at, win);
            frames[(size_t) s].push_back (den == 0.0 ? std::numeric_limits<double>::infinity() : 10.0 * std::log10 (num / den));
        }
    }
    std::array<double, kStems> out {};
    for (int s = 0; s < kStems; ++s) out[(size_t) s] = median (frames[(size_t) s]);
    return out;
}

struct PathResult
{
    bool ok = false;
    juce::String message;
    double seconds = 0;
    std::array<Buffer, kStems> est;
    std::vector<int> boundaries;   // segment starts, for seam checks (stream)
};

PathResult readStemFolder (const juce::File& dir, int length, const std::array<juce::String, kStems>& files)
{
    PathResult r;
    for (int s = 0; s < kStems; ++s)
    {
        double rate = 0;
        if (! readWav (dir.getChildFile (files[(size_t) s]), r.est[(size_t) s], rate, length))
        { r.message = "missing or unreadable " + files[(size_t) s]; return r; }
        if (rate != 44100.0) { r.message = "stem rate " + juce::String (rate); return r; }
    }
    r.ok = true;
    return r;
}

const std::array<juce::String, kStems> kOurNames { kOurFiles[0], kOurFiles[1], kOurFiles[2], kOurFiles[3] };

double now() { return juce::Time::getMillisecondCounterHiRes() * 0.001; }

PathResult runOnnx (StemProvider& p, const Track& t, const juce::File& work)
{
    PathResult r;
    auto dir = work.getChildFile ("onnx"); dir.deleteRecursively();
    if (! p.neuralAvailable()) { r.message = "ONNX model not available"; return r; }
    const double t0 = now();
    juce::String msg;
    const bool ok = p.runNeuralSeparation (t.mixtureFile, dir, msg);
    const double secs = now() - t0;
    if (! ok) { r.message = msg; return r; }
    r = readStemFolder (dir, t.length, kOurNames);
    r.seconds = secs;
    dir.deleteRecursively();
    return r;
}

PathResult runStream (StemProvider& p, const Track& t, const juce::File& work, double playheadFraction)
{
    PathResult r;
    auto dir = work.getChildFile ("stream"); dir.deleteRecursively();
    if (! p.neuralAvailable()) { r.message = "ONNX model not available"; return r; }
    std::vector<int> starts;
    double firstReady = -1;
    const double t0 = now();
    auto onStem = [&] (int lane, std::shared_ptr<const DeckPlayer::LoadedAudio> snap)
    {
        if (lane != DeckPlayer::drumsStem || snap == nullptr || snap->progressive == nullptr) return;
        if (firstReady < 0) firstReady = now() - t0;
        if (! snap->progressive->windows.empty())
            starts.push_back ((int) snap->progressive->windows.back()->start);
    };
    juce::String msg;
    const auto playhead = (juce::int64) (playheadFraction * t.length);
    const bool ok = p.runNeuralSeparationStreaming (t.mixtureFile, dir, playhead, onStem, msg);
    const double secs = now() - t0;
    if (! ok) { r.message = msg; return r; }
    r = readStemFolder (dir, t.length, kOurNames);
    r.seconds = secs;
    std::sort (starts.begin(), starts.end());
    starts.erase (std::unique (starts.begin(), starts.end()), starts.end());
    r.boundaries = starts;
    r.message = "first segment after " + juce::String (firstReady, 2) + " s";
    dir.deleteRecursively();
    return r;
}

PathResult runRtss (const Track& t)
{
    PathResult r;
    RealTimeStemSeparator sep;
    constexpr int block = 512;
    sep.prepare (t.rate, block);
    for (auto& b : r.est) { b.setSize (2, t.length); b.clear(); }
    const double t0 = now();
    for (int at = 0; at < t.length; at += block)
    {
        const int n = juce::jmin (block, t.length - at);
        sep.process (t.mixture.getReadPointer (0, at), t.mixture.getReadPointer (1, at), n,
                     r.est[0].getWritePointer (0, at), r.est[0].getWritePointer (1, at),
                     r.est[1].getWritePointer (0, at), r.est[1].getWritePointer (1, at),
                     r.est[2].getWritePointer (0, at), r.est[2].getWritePointer (1, at),
                     r.est[3].getWritePointer (0, at), r.est[3].getWritePointer (1, at));
    }
    r.seconds = now() - t0;
    r.ok = true;
    return r;
}

// v4 spectral separator. Its stems are the input delayed by a fixed latency, so the
// run feeds latency extra zeros and drops that many samples from the front: the
// grade then sees the stems on the references' timeline. Each 512-sample block is
// timed; the note column carries latency and per-block CPU.
bool applyTune (SpectralStemSeparator::Tuning& t, const juce::String& spec)
{
    for (auto kv : juce::StringArray::fromTokens (spec, ",", ""))
    {
        const auto k = kv.upToFirstOccurrenceOf ("=", false, false).trim();
        const auto v = kv.fromFirstOccurrenceOf ("=", false, false).trim();
        if (k.isEmpty()) continue;
        if (k == "order") t.fftOrder = v.getIntValue();
        else if (k == "past") t.pastFrames = v.getIntValue();
        else if (k == "look") t.lookFrames = v.getIntValue();
        else if (k == "freqHz") t.freqHalfHz = v.getFloatValue();
        else if (k == "dpow") t.drumPower = v.getFloatValue();
        else if (k == "dbias") t.drumBias = v.getFloatValue();
        else if (k == "bassLo") t.bassLoHz = v.getFloatValue();
        else if (k == "bassHi") t.bassHiHz = v.getFloatValue();
        else if (k == "vocLo") t.vocLoHz = v.getFloatValue();
        else if (k == "vocHi") t.vocHiHz = v.getFloatValue();
        else if (k == "cLo") t.centreLo = v.getFloatValue();
        else if (k == "cHi") t.centreHi = v.getFloatValue();
        else if (k == "vpow") t.vocPower = v.getFloatValue();
        else if (k == "lowDrum") t.lowDrumMax = v.getFloatValue();
        else { std::cerr << "unknown tune key " << k << "\n"; return false; }
    }
    return true;
}

PathResult runSpectral (const Track& t, const SpectralStemSeparator::Tuning& tuning)
{
    PathResult r;
    SpectralStemSeparator sep;
    sep.setTuning (tuning);
    constexpr int block = 512;
    sep.prepare (t.rate, block);
    const int lat = sep.getLatencySamples();
    const int total = t.length + lat;
    std::array<Buffer, kStems> raw;
    for (auto& b : raw) { b.setSize (2, total + block); b.clear(); }
    Buffer in (2, total + block); in.clear();
    for (int c = 0; c < 2; ++c) in.copyFrom (c, 0, t.mixture, c, 0, t.length);
    std::vector<double> blockUs;
    blockUs.reserve ((size_t) (total / block + 1));
    const double t0 = now();
    for (int at = 0; at < total; at += block)
    {
        const double b0 = now();
        sep.process (in.getReadPointer (0, at), in.getReadPointer (1, at), block,
                     raw[0].getWritePointer (0, at), raw[0].getWritePointer (1, at),
                     raw[1].getWritePointer (0, at), raw[1].getWritePointer (1, at),
                     raw[2].getWritePointer (0, at), raw[2].getWritePointer (1, at),
                     raw[3].getWritePointer (0, at), raw[3].getWritePointer (1, at));
        blockUs.push_back ((now() - b0) * 1.0e6);
    }
    r.seconds = now() - t0;
    for (int s = 0; s < kStems; ++s)
    {
        r.est[(size_t) s].setSize (2, t.length);
        for (int c = 0; c < 2; ++c) r.est[(size_t) s].copyFrom (c, 0, raw[(size_t) s], c, lat, t.length);
    }
    auto sorted = blockUs; std::sort (sorted.begin(), sorted.end());
    double mean = 0; for (auto v : blockUs) mean += v; mean /= (double) std::max<size_t> (1, blockUs.size());
    r.message = "latency=" + juce::String (lat) + " (" + juce::String (1000.0 * lat / t.rate, 1) + " ms)"
              + " cpu_us_per_512: mean " + juce::String (mean, 1)
              + " p99 " + juce::String (sorted[(size_t) (0.99 * (double) (sorted.size() - 1))], 1)
              + " max " + juce::String (sorted.back(), 1);
    r.ok = true;
    return r;
}

// RTSS's four outputs add up to an LR4 allpass of its input (by design, so the
// bass kill is real; see RealTimeStemSeparator.h). SDR is phase-sensitive, so the
// plain "rtss" row also charges that inaudible phase turn as error. "rtss-ap"
// grades against references passed through the same allpass, made exactly by
// running each reference through a fresh separator and summing its outputs.
Track allpassReferences (const Track& t)
{
    Track a;
    a.name = t.name; a.mixtureFile = t.mixtureFile; a.rate = t.rate; a.length = t.length;
    {
        // The mixture too, so the row's sum check reads near-exact if the
        // allpass claim holds (it is the check that the references are right).
        auto parts = runRtss (t);
        a.mixture.setSize (2, t.length); a.mixture.clear();
        for (auto& b : parts.est)
            for (int c = 0; c < 2; ++c) a.mixture.addFrom (c, 0, b, c, 0, t.length);
    }
    for (int s = 0; s < kStems; ++s)
    {
        Track one; one.rate = t.rate; one.length = t.length; one.mixture = t.refs[(size_t) s];
        auto parts = runRtss (one);
        a.refs[(size_t) s].setSize (2, t.length);
        a.refs[(size_t) s].clear();
        for (auto& b : parts.est)
            for (int c = 0; c < 2; ++c) a.refs[(size_t) s].addFrom (c, 0, b, c, 0, t.length);
    }
    return a;
}

PathResult runDemucs (StemProvider& p, const Track& t, const juce::File& work)
{
    PathResult r;
    auto dir = work.getChildFile ("demucs"); dir.deleteRecursively();
    const auto command = p.getSeparatorCommand();
    if (command.trim().isEmpty()) { r.message = "no separator command detected"; return r; }
    const double t0 = now();
    juce::String msg;
    const bool ok = StemProvider::runSeparatorCommand (command, t.mixtureFile, dir, msg);
    const double secs = now() - t0;
    if (! ok) { r.message = msg; return r; }
    r = readStemFolder (dir, t.length, kOurNames);
    r.seconds = secs;
    r.message = command;
    dir.deleteRecursively();
    return r;
}

PathResult runScnet (const Track& t, const juce::File& work, const juce::String& cli, const juce::String& model)
{
    PathResult r;
    auto dir = work.getChildFile ("scnet"); dir.deleteRecursively();
    juce::ChildProcess proc;
    // --warm-model warms before the clock in its own report; we time the whole
    // process, which includes model load and warmup (honest per-song cost).
    const double t0 = now();
    if (! proc.start (juce::StringArray { cli, model, t.mixtureFile.getFullPathName(), dir.getFullPathName(), "--warm-model" }))
    { r.message = "could not start SCNet CLI"; return r; }
    const auto out = proc.readAllProcessOutput();
    proc.waitForProcessToFinish (60 * 60 * 1000);
    const double secs = now() - t0;
    if (proc.getExitCode() != 0) { r.message = "SCNet CLI failed: " + out.getLastCharacters (300); return r; }
    r = readStemFolder (dir, t.length, kOurNames);
    r.seconds = secs;
    // Separation-only time from its own report, when present.
    const auto json = juce::JSON::parse (dir.getChildFile ("report.json"));
    if (auto* o = json.getDynamicObject())
        r.message = "processing_seconds=" + o->getProperty ("processing_seconds").toString();
    dir.deleteRecursively();
    return r;
}

// One row per (track, path). Keys are stable so shards can be merged.
struct Row
{
    juce::String track, path;
    double duration = 0, seconds = 0;
    std::array<double, kStems> sdr {}, globalSdr {}, gainDb {};
    std::array<int, kStems> bestRef {};
    double reconDb = 0;
    // stream-only
    double vsOneShotDb = std::nan (""), seamExcessDb = std::nan (""), seamControlDb = std::nan ("");
    juce::String note;
};

Row grade (const Track& t, const juce::String& path, const PathResult& r)
{
    Row row; row.track = t.name; row.path = path;
    row.duration = t.length / t.rate; row.seconds = r.seconds; row.note = r.message;
    row.sdr = musevalSdr (r.est, t.refs, t.rate);
    for (int s = 0; s < kStems; ++s)
    {
        const auto& e = r.est[(size_t) s];
        row.globalSdr[(size_t) s] = dbRatio (energy (t.refs[(size_t) s], 0, t.length), errEnergy (e, t.refs[(size_t) s], 0, t.length));
        const double ee = dot (e, e);
        // Gain that would best fit the estimate to the truth: + means ours is too quiet.
        row.gainDb[(size_t) s] = ee > 0 ? 20.0 * std::log10 (std::abs (dot (e, t.refs[(size_t) s]) / ee) + 1.0e-12) : std::nan ("");
        double best = -1e9; int arg = -1;
        for (int j = 0; j < kStems; ++j)
        {
            const double v = dbRatio (energy (t.refs[(size_t) j], 0, t.length), errEnergy (e, t.refs[(size_t) j], 0, t.length));
            if (v > best) { best = v; arg = j; }
        }
        row.bestRef[(size_t) s] = arg;
    }
    Buffer sum (2, t.length); sum.clear();
    for (const auto& e : r.est) for (int c = 0; c < 2; ++c) sum.addFrom (c, 0, e, c, 0, t.length);
    row.reconDb = dbRatio (energy (t.mixture, 0, t.length), errEnergy (sum, t.mixture, 0, t.length));
    return row;
}

// Seams: error energy in short frames centred on segment boundaries, against the
// error energy of all frames, for the streamed output and (as a control, at the
// same places) the one-shot output.
void gradeSeams (Row& row, const Track& t, const PathResult& stream, const PathResult* oneShot)
{
    const int half = (int) (0.025 * t.rate);   // 50 ms frames around each boundary
    auto excess = [&] (const PathResult& r)
    {
        double atB = 0, all = 0; int nB = 0;
        for (int s = 0; s < kStems; ++s) all += errEnergy (r.est[(size_t) s], t.refs[(size_t) s], 0, t.length);
        for (int b : stream.boundaries)
        {
            if (b - half < 0 || b + half > t.length) continue;
            for (int s = 0; s < kStems; ++s) atB += errEnergy (r.est[(size_t) s], t.refs[(size_t) s], b - half, 2 * half);
            ++nB;
        }
        if (nB == 0) return std::nan ("");
        return dbRatio (atB / (nB * 2.0 * half), all / (double) t.length);
    };
    row.seamExcessDb = excess (stream);
    if (oneShot != nullptr && oneShot->ok)
    {
        row.seamControlDb = excess (*oneShot);
        double num = 0, den = 0;
        for (int s = 0; s < kStems; ++s)
        {
            num += energy (oneShot->est[(size_t) s], 0, t.length);
            den += errEnergy (stream.est[(size_t) s], oneShot->est[(size_t) s], 0, t.length);
        }
        row.vsOneShotDb = dbRatio (num, den);
    }
}

juce::String fmt (double v, int dp = 2) { return std::isfinite (v) ? juce::String (v, dp) : juce::String ("nan"); }

juce::String rowToTsv (const Row& r)
{
    juce::StringArray f { r.track, r.path, fmt (r.duration, 3), fmt (r.seconds, 3) };
    for (int s = 0; s < kStems; ++s) f.add (fmt (r.sdr[(size_t) s], 3));
    for (int s = 0; s < kStems; ++s) f.add (fmt (r.globalSdr[(size_t) s], 3));
    for (int s = 0; s < kStems; ++s) f.add (fmt (r.gainDb[(size_t) s], 3));
    for (int s = 0; s < kStems; ++s) f.add (juce::String (r.bestRef[(size_t) s]));
    f.add (fmt (r.reconDb, 3)); f.add (fmt (r.vsOneShotDb, 3)); f.add (fmt (r.seamExcessDb, 3)); f.add (fmt (r.seamControlDb, 3));
    f.add (r.note.replaceCharacters ("\t\n\r", "   "));
    return f.joinIntoString ("\t");
}

bool tsvToRow (const juce::String& line, Row& r)
{
    juce::StringArray f; f.addTokens (line, "\t", "");
    if (f.size() < 25 || f[0].startsWith ("#")) return false;
    auto d = [&] (int i) { return f[i] == "nan" ? std::nan ("") : f[i].getDoubleValue(); };
    r.track = f[0]; r.path = f[1]; r.duration = d (2); r.seconds = d (3);
    for (int s = 0; s < kStems; ++s) { r.sdr[(size_t) s] = d (4 + s); r.globalSdr[(size_t) s] = d (8 + s); r.gainDb[(size_t) s] = d (12 + s); r.bestRef[(size_t) s] = f[16 + s].getIntValue(); }
    r.reconDb = d (20); r.vsOneShotDb = d (21); r.seamExcessDb = d (22); r.seamControlDb = d (23); r.note = f[24];
    return true;
}

double mean (const std::vector<double>& v)
{
    double s = 0; int n = 0;
    for (double x : v) if (std::isfinite (x)) { s += x; ++n; }
    return n ? s / n : std::nan ("");
}

int summarise (const juce::File& report, const juce::StringArray& tsvs)
{
    std::map<juce::String, std::map<juce::String, Row>> byPath;   // path -> track -> row (last wins)
    for (const auto& name : tsvs)
    {
        juce::StringArray lines; juce::File (name).readLines (lines);
        for (const auto& l : lines) { Row r; if (tsvToRow (l, r)) byPath[r.path][r.track] = r; }
    }
    std::ostringstream o;
    o << std::fixed << std::setprecision (2);
    o << "StemDeck separation check: SDR on real multitrack music with true stems\n"
      << "Material: MUSDB18-HQ test set (44.1 kHz, full-length songs), tracks listed below.\n"
      << "SDR: BSS Eval v4 as museval computes it (1 s frames, median per track).\n"
      << "'median' = median over tracks (the published convention); 'mean' = mean over tracks.\n"
      << "'avg' = mean of the four per-stem figures. Ours 'music' is graded against MUSDB 'other'.\n\n";
    std::vector<std::string> order { "onnx", "stream", "scnet", "demucs", "rtss", "rtss-ap" };
    for (auto& [path, _] : byPath)
        if (std::find (order.begin(), order.end(), path.toStdString()) == order.end()) order.push_back (path.toStdString());
    o << "path      tracks  drums   bass    other   vocals  | avg     (median over tracks)\n";
    for (auto& pathName : order)
    {
        const char* p = pathName.c_str();
        auto it = byPath.find (p); if (it == byPath.end()) continue;
        std::array<std::vector<double>, kStems> v;
        for (auto& [_, r] : it->second) for (int s = 0; s < kStems; ++s) v[(size_t) s].push_back (r.sdr[(size_t) s]);
        double avg = 0;
        o << std::left << std::setw (10) << p << std::right << std::setw (6) << it->second.size() << "  ";
        for (int s = 0; s < kStems; ++s) { const double m = median (v[(size_t) s]); avg += m / kStems; o << std::setw (6) << m << "  "; }
        o << "| " << avg << "\n";
    }
    o << "\npath      tracks  drums   bass    other   vocals  | avg     (mean over tracks)\n";
    for (auto& pathName : order)
    {
        const char* p = pathName.c_str();
        auto it = byPath.find (p); if (it == byPath.end()) continue;
        std::array<std::vector<double>, kStems> v;
        for (auto& [_, r] : it->second) for (int s = 0; s < kStems; ++s) v[(size_t) s].push_back (r.sdr[(size_t) s]);
        double avg = 0;
        o << std::left << std::setw (10) << p << std::right << std::setw (6) << it->second.size() << "  ";
        for (int s = 0; s < kStems; ++s) { const double m = mean (v[(size_t) s]); avg += m / kStems; o << std::setw (6) << m << "  "; }
        o << "| " << avg << "\n";
    }
    o << "\nSanity per path (means over tracks):\n"
      << "path      RTF     fit-gain dB (d/b/o/v; + = ours too quiet)   sum-vs-mix SNR  stems on wrong source\n";
    for (auto& pathName : order)
    {
        const char* p = pathName.c_str();
        auto it = byPath.find (p); if (it == byPath.end()) continue;
        double secs = 0, dur = 0; std::array<std::vector<double>, kStems> g; std::vector<double> rec; int swaps = 0;
        for (auto& [_, r] : it->second)
        {
            secs += r.seconds; dur += r.duration; rec.push_back (r.reconDb);
            for (int s = 0; s < kStems; ++s) { g[(size_t) s].push_back (r.gainDb[(size_t) s]); swaps += r.bestRef[(size_t) s] != s; }
        }
        o << std::left << std::setw (10) << p << std::right << std::setw (6) << std::setprecision (3) << secs / dur << std::setprecision (2) << "  ";
        for (int s = 0; s < kStems; ++s) o << std::setw (6) << mean (g[(size_t) s]) << " ";
        o << "          " << std::setw (8) << mean (rec) << "        " << swaps << " of " << it->second.size() * kStems << "\n";
    }
    if (auto it = byPath.find ("stream"); it != byPath.end())
    {
        std::vector<double> vs, ex, ctl;
        for (auto& [_, r] : it->second) { vs.push_back (r.vsOneShotDb); ex.push_back (r.seamExcessDb); ctl.push_back (r.seamControlDb); }
        o << "\nProgressive (stream) against one-shot (onnx), means over tracks:\n"
          << "  stream vs one-shot output SNR: " << mean (vs) << " dB (identical output would be inf)\n"
          << "  error at segment boundaries (50 ms frames) vs the song average: stream " << mean (ex)
          << " dB, one-shot at the same places " << mean (ctl) << " dB\n";
    }
    o << "\nPer track (museval SDR d/b/o/v, RTF):\n";
    for (auto& pathName : order)
    {
        const char* p = pathName.c_str();
        auto it = byPath.find (p); if (it == byPath.end()) continue;
        o << "  [" << p << "]\n";
        for (auto& [name, r] : it->second)
        {
            o << "    " << std::left << std::setw (48) << name.toStdString() << std::right;
            for (int s = 0; s < kStems; ++s) o << std::setw (7) << r.sdr[(size_t) s];
            o << "   rtf " << std::setprecision (3) << r.seconds / r.duration << std::setprecision (2);
            if (std::isfinite (r.vsOneShotDb)) o << "   vs-one-shot " << r.vsOneShotDb << " seam " << r.seamExcessDb << "/" << r.seamControlDb;
            o << "\n";
        }
    }
    report.replaceWithText (o.str());
    std::cout << o.str();
    return 0;
}
// The scorer graded against generated stems whose answers are known exactly.
// This checks the arithmetic only; it says nothing about any separator.
int selfTest()
{
    Track t; t.name = "generated"; t.rate = 44100.0; t.length = 30 * 44100;
    juce::Random rng (7);
    t.mixture.setSize (2, t.length); t.mixture.clear();
    for (int s = 0; s < kStems; ++s)
    {
        auto& b = t.refs[(size_t) s]; b.setSize (2, t.length);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < t.length; ++i)
                b.setSample (c, i, 0.1f * (float) std::sin (2.0 * juce::MathConstants<double>::pi * (55.0 * (s + 1) + c) * i / t.rate)
                                   + 0.05f * (rng.nextFloat() * 2.0f - 1.0f));
        for (int c = 0; c < 2; ++c) t.mixture.addFrom (c, 0, b, c, 0, t.length);
    }
    int failures = 0;
    auto expect = [&] (const char* what, double got, double want, double tol)
    {
        const bool ok = std::abs (got - want) <= tol;
        std::cout << (ok ? "  ok   " : "  FAIL ") << what << ": " << got << " (want " << want << ")\n";
        failures += ok ? 0 : 1;
    };
    // Half-level estimates: error = 0.5 ref, so SDR = 10 log10 (1 / 0.25) = 6.02 dB, fit gain +6.02 dB.
    PathResult half; half.ok = true;
    for (int s = 0; s < kStems; ++s) { half.est[(size_t) s].makeCopyOf (t.refs[(size_t) s]); half.est[(size_t) s].applyGain (0.5f); }
    auto row = grade (t, "half", half);
    for (int s = 0; s < kStems; ++s) { expect ("half-level SDR", row.sdr[(size_t) s], 6.0206, 0.01); expect ("half-level fit gain", row.gainDb[(size_t) s], 6.0206, 0.01); }
    expect ("half-level sum vs mix", row.reconDb, 6.0206, 0.01);
    // Truth plus independent noise 20 dB below each stem: SDR about 20 dB.
    PathResult noisy; noisy.ok = true;
    for (int s = 0; s < kStems; ++s)
    {
        auto& e = noisy.est[(size_t) s]; e.makeCopyOf (t.refs[(size_t) s]);
        const double rms = std::sqrt (energy (t.refs[(size_t) s], 0, t.length) / (2.0 * t.length));
        const float a = (float) (rms * 0.1 * std::sqrt (3.0));   // uniform noise with rms = rms/10
        for (int c = 0; c < 2; ++c) for (int i = 0; i < t.length; ++i) e.addSample (c, i, a * (rng.nextFloat() * 2.0f - 1.0f));
    }
    row = grade (t, "noisy", noisy);
    for (int s = 0; s < kStems; ++s) expect ("-20 dB noise SDR", row.sdr[(size_t) s], 20.0, 0.3);
    // Swapped bass and vocals must be caught.
    PathResult swapped; swapped.ok = true;
    for (int s = 0; s < kStems; ++s) swapped.est[(size_t) s].makeCopyOf (t.refs[(size_t) (s == 1 ? 3 : s == 3 ? 1 : s)]);
    row = grade (t, "swapped", swapped);
    expect ("swap detected (bass -> vocals)", row.bestRef[1], 3, 0);
    expect ("swap detected (vocals -> bass)", row.bestRef[3], 1, 0);
    expect ("unswapped drums", row.bestRef[0], 0, 0);
    // A silent stretch in one reference drops those frames for every stem (museval rule).
    for (int c = 0; c < 2; ++c) t.refs[0].clear (c, 0, 10 * 44100);
    row = grade (t, "half-gap", half);
    expect ("silent-reference frames skipped", row.sdr[0], 6.0206, 0.01);
    std::cout << (failures == 0 ? "self-test passed\n" : "self-test FAILED\n");
    return failures == 0 ? 0 : 1;
}
} // namespace

// Regions made in any order must be bit-exact slices of one whole-track run, or
// the fast tier would seam where regions meet and replays would differ.
int regionCheck (const juce::File& dir)
{
    Track t;
    if (! loadTrack (dir, t)) { std::cerr << "cannot read " << dir.getFullPathName() << "\n"; return 2; }
    SpectralStemSeparator::Tuning tu;
    auto read = [&] (float* l, float* r, juce::int64 start, int n)
    {
        juce::FloatVectorOperations::copy (l, t.mixture.getReadPointer (0, (int) start), n);
        juce::FloatVectorOperations::copy (r, t.mixture.getReadPointer (1, (int) start), n);
    };
    std::array<Buffer, kStems> whole;
    const double t0 = now();
    SpectralStemSeparator::renderRegion (tu, t.rate, read, t.length, 0, t.length, whole);
    const double wholeSecs = now() - t0;
    const int hop = SpectralStemSeparator::regionHop (tu, t.rate);
    const int region = hop * ((int) (4.0 * t.rate) / hop);
    std::vector<int> order;
    for (int k = 0; (juce::int64) k * region < t.length; ++k) order.push_back (k);
    std::reverse (order.begin(), order.end());
    std::swap (order[0], order[order.size() / 2]);
    double worst = 0, worstSum = 0, regionSecs = 0, maxRegion = 0;
    for (int k : order)
    {
        const int start = k * region, len = juce::jmin (region, t.length - start);
        std::array<Buffer, kStems> part;
        const double r0 = now();
        SpectralStemSeparator::renderRegion (tu, t.rate, read, t.length, start, len, part);
        const double rs = now() - r0; regionSecs += rs; maxRegion = juce::jmax (maxRegion, rs);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < len; ++i)
            {
                float sum = 0;
                for (int s = 0; s < kStems; ++s)
                {
                    const float v = part[(size_t) s].getSample (c, i);
                    worst = juce::jmax (worst, (double) std::abs (v - whole[(size_t) s].getSample (c, start + i)));
                    sum += v;
                }
                worstSum = juce::jmax (worstSum, (double) std::abs (sum - t.mixture.getSample (c, start + i)));
            }
    }
    std::cout << t.name << ": " << order.size() << " regions of " << region << " samples, out of order\n"
              << "  largest difference from the whole-track run: " << worst << "\n"
              << "  largest |sum of stems - mix|: " << worstSum << "\n"
              << "  whole track " << wholeSecs << " s; regions " << regionSecs << " s in all, slowest " << maxRegion << " s\n";
    return worst == 0.0 ? 0 : 1;
}

// Seam between the fast tier and neural windows, as the deck plays it. The "neural"
// windows are the TRUE MUSDB stems: further from the DSP estimate than any model,
// so the worst case for a seam. A stem is cut, the deck plays across (A) the edges
// of a neural window over fast windows and (B) a neural window published while the
// playhead is inside it, played in real time so the 30 ms publication fade happens
// on the clock. Click measure: energy of the second difference (a high-pass that
// steps and corners light up) in 5 ms frames; the worst frame within +-20 ms of the
// seam, against the median frame over the surrounding 2 s, in dB. The same measure
// on a fast-only render at the same places is the control.
// Time to neural stems, as a DJ hears them. Runs the real streamed ONNX path
// (StemProvider::runNeuralSeparationStreaming, playhead-first, following jumps)
// while a simulated playhead plays in real time from `startFrac` of the track and
// jumps to `jumpFrac` after `jumpAfter` seconds. Reports: seconds from the call to
// the first neural window under the playhead; seconds from the jump to a neural
// window under the new playhead; seconds per window; and the share of the played
// seconds that had a neural window under them (the rest plays the fast tier).
int neuralTimingCheck (const juce::File& dir, double startFrac, double jumpAfter, double jumpFrac, double playSeconds)
{
    Track t;
    if (! loadTrack (dir, t)) { std::cerr << "cannot read " << dir.getFullPathName() << "\n"; return 2; }
    StemProvider p;
    if (! p.neuralAvailable()) { std::cerr << "ONNX model not available\n"; return 2; }
    const double sr = t.rate;
    std::mutex lock;
    std::vector<std::pair<juce::int64, juce::int64>> covered;   // [start, end) of published neural windows
    std::vector<double> publishTimes;
    const double t0 = now();
    auto playheadAt = [&] (double wall) -> juce::int64
    {
        const double el = wall - t0;
        const double pos = el < jumpAfter ? startFrac * t.length + el * sr
                                          : jumpFrac * t.length + (el - jumpAfter) * sr;
        return (juce::int64) juce::jlimit (0.0, (double) t.length - 1, pos);
    };
    auto onStem = [&] (int lane, std::shared_ptr<const DeckPlayer::LoadedAudio> snap)
    {
        if (lane != DeckPlayer::drumsStem || snap == nullptr || snap->progressive == nullptr) return;
        const std::lock_guard<std::mutex> g (lock);
        for (const auto& w : snap->progressive->windows)
        {
            const auto span = std::make_pair (w->start, w->end());
            if (std::find (covered.begin(), covered.end(), span) == covered.end())
            { covered.push_back (span); publishTimes.push_back (now() - t0); }
        }
    };
    auto coveredAt = [&] (juce::int64 pos)
    {
        const std::lock_guard<std::mutex> g (lock);
        for (const auto& c : covered) if (pos >= c.first && pos < c.second) return true;
        return false;
    };
    std::atomic<bool> finished { false }, stopNow { false };
    juce::String msg;
    auto dirOut = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("sd-neural-timing");
    dirOut.deleteRecursively();
    std::thread worker ([&]
    {
        p.runNeuralSeparationStreaming (t.mixtureFile, dirOut, playheadAt (now()), onStem, msg,
                                        [&] { return stopNow.load(); },
                                        [&] { return (int64_t) playheadAt (now()); });
        finished = true;
    });
    double firstAt = -1, afterJump = -1; int playedTicks = 0, neuralTicks = 0;
    const double tick = 0.01;
    for (double el = 0; el < playSeconds; el += tick)
    {
        while (now() - t0 < el) juce::Thread::sleep (2);
        const bool n = coveredAt (playheadAt (t0 + el));
        ++playedTicks; if (n) ++neuralTicks;
        if (n && firstAt < 0 && el < jumpAfter) firstAt = el;
        if (n && afterJump < 0 && el >= jumpAfter) afterJump = el - jumpAfter;
    }
    stopNow = true;                     // the play is over: no need to finish the track
    worker.join();
    dirOut.deleteRecursively();
    double perWindow = 0;
    if (publishTimes.size() > 2) perWindow = (publishTimes.back() - publishTimes[1]) / (double) (publishTimes.size() - 2);
    std::cout << t.name << "  (" << std::fixed << std::setprecision (1) << t.length / sr << " s)\n"
              << "  first neural under the playhead: " << std::setprecision (2) << firstAt << " s after the request\n"
              << "  after a jump to " << (int) (jumpFrac * 100) << "%: " << afterJump << " s\n"
              << "  windows published " << covered.size() << ", about " << perWindow << " s each (window "
              << (covered.empty() ? 0.0 : (covered[0].second - covered[0].first) / sr) << " s of audio)\n"
              << "  played " << playSeconds << " s, neural under the playhead for "
              << std::setprecision (1) << 100.0 * neuralTicks / juce::jmax (1, playedTicks) << "%\n"
              << "  stopped after " << std::setprecision (2) << (now() - t0) << " s" << "\n";
    return 0;
}

int tierSeamCheck (const juce::File& dir)
{
    Track t;
    if (! loadTrack (dir, t)) { std::cerr << "cannot read " << dir.getFullPathName() << "\n"; return 2; }
    const double sr = t.rate;
    auto original = std::make_shared<DeckPlayer::LoadedAudio>();
    original->audio = t.mixture;
    original->sourceSampleRate = sr;
    original->path = t.mixtureFile.getFullPathName();
    auto read = [&] (float* l, float* r, juce::int64 start, int n)
    {
        juce::FloatVectorOperations::copy (l, t.mixture.getReadPointer (0, (int) start), n);
        juce::FloatVectorOperations::copy (r, t.mixture.getReadPointer (1, (int) start), n);
    };
    const int region = SpectralStemSeparator::tierRegionFrames (sr);
    std::vector<std::shared_ptr<const ProgressiveStemBuffer::Window>> fast;
    for (juce::int64 k = (juce::int64) (40.0 * sr) / region; k * region < (juce::int64) (80.0 * sr) && k * region < t.length; ++k)
    {
        auto w = std::make_shared<ProgressiveStemBuffer::Window>();
        w->start = k * region; w->fast = true;
        SpectralStemSeparator::renderRegion ({}, sr, read, t.length, w->start,
                                             (int) juce::jmin<juce::int64> (region, t.length - w->start), w->stems);
        fast.push_back (w);
    }
    const int nStart = (int) (60.0 * sr), nLen = 343980;
    auto neural = std::make_shared<ProgressiveStemBuffer::Window>();
    neural->start = nStart;
    for (int s = 0; s < kStems; ++s)
    {
        neural->stems[(size_t) s].setSize (2, nLen);
        for (int c = 0; c < 2; ++c) neural->stems[(size_t) s].copyFrom (c, 0, t.refs[(size_t) s], c, nStart, nLen);
    }
    auto wide = std::make_shared<ProgressiveStemBuffer::Window>();   // true stems over 40-80 s: no edge near the seams
    wide->start = (juce::int64) (40.0 * sr);
    for (int s = 0; s < kStems; ++s)
    {
        const int len = (int) juce::jmin<juce::int64> ((juce::int64) (40.0 * sr), t.length - wide->start);
        wide->stems[(size_t) s].setSize (2, len);
        for (int c = 0; c < 2; ++c) wide->stems[(size_t) s].copyFrom (c, 0, t.refs[(size_t) s], c, (int) wide->start, len);
    }
    auto wideBuffer = [&]
    {
        auto b = std::make_shared<ProgressiveStemBuffer>();
        b->sampleRate = sr; b->fastTier = true;
        b->windows.push_back (wide);
        b->finalise();
        return std::shared_ptr<const ProgressiveStemBuffer> (b);
    };
    auto makeBuffer = [&] (bool withNeural, double publishedMs)
    {
        auto b = std::make_shared<ProgressiveStemBuffer>();
        b->sampleRate = sr; b->fastTier = true;
        b->windows = fast;
        if (withNeural)
        {
            auto n = std::make_shared<ProgressiveStemBuffer::Window> (*neural);
            n->publishedMs = publishedMs;
            b->windows.push_back (n);
        }
        b->finalise();
        return std::shared_ptr<const ProgressiveStemBuffer> (b);
    };
    constexpr int block = 512;
    auto render = [&] (std::shared_ptr<const ProgressiveStemBuffer> buffer, std::array<float, 5> gains,
                       double fromSec, double seconds, bool realtime)
    {
        DeckPlayer player;
        player.prepare (sr, block, 2);
        player.setLoadedAudio (original);
        for (int lane = 1; lane < 5; ++lane)
        {
            auto a = std::make_shared<DeckPlayer::LoadedAudio>();
            a->audio.setSize (2, 1); a->audio.clear();
            a->logicalLengthSamples = t.length; a->sourceSampleRate = sr;
            a->progressive = buffer; a->progressiveStem = lane - 1; a->originalMix = original;
            player.setStemAudio (lane, a);
        }
        player.seekToSamples (fromSec * sr);
        TimePitchDecision pitch;
        std::array<float, 5> pitches {};
        const int total = (int) (seconds * sr);
        Buffer out (2, total); out.clear();
        juce::AudioBuffer<float> blockOut (2, block);
        const double wall0 = juce::Time::getMillisecondCounterHiRes();
        for (int at = 0; at + block <= total; at += block)
        {
            if (realtime)
                while (juce::Time::getMillisecondCounterHiRes() - wall0 < 1000.0 * at / sr) juce::Thread::sleep (1);
            blockOut.clear();
            player.process (blockOut, 0, block, true, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                            1.0f, pitch, gains, pitches, {});
            for (int c = 0; c < 2; ++c) out.copyFrom (c, at, blockOut, c, 0, block);
        }
        return out;
    };
    auto frames = [&] (const Buffer& x)
    {
        const int f = (int) (0.005 * sr);
        std::vector<double> e ((size_t) (x.getNumSamples() / f), 0.0);
        for (int c = 0; c < 2; ++c)
        {
            const float* p = x.getReadPointer (c);
            for (int i = 2; i < x.getNumSamples(); ++i)
            {
                const double d = p[i] - 2.0 * p[i - 1] + p[i - 2];
                if ((size_t) (i / f) < e.size()) e[(size_t) (i / f)] += d * d;
            }
        }
        return e;
    };
    // Worst 5 ms frame within +-20 ms of a point, in dB of second-difference energy.
    auto worstNear = [&] (const std::vector<double>& e, double atSec, double fromSec, double spanSec = 0.02)
    {
        const int f = (int) (0.005 * sr);
        const int centre = (int) ((atSec - fromSec) * sr) / f, near = (int) std::ceil (spanSec / 0.005);
        double worst = 1e-30;
        for (int i = centre - near; i <= centre + near; ++i)
            if (i >= 0 && i < (int) e.size()) worst = juce::jmax (worst, e[(size_t) i]);
        return 10.0 * std::log10 (worst);
    };
    std::cout << t.name << "\n";
    // A seam adds a click when the blended render has more high-frequency energy
    // at the seam than BOTH sources have there on their own. Reported: blended
    // minus the louder source, worst frame within +-20 ms (0 or below = nothing added).
    struct Cut { const char* name; std::array<float, 5> gains; };
    for (const Cut& cut : { Cut { "vocals cut", { 1, 1, 1, 1, 0 } }, Cut { "drums cut", { 1, 0, 1, 1, 1 } },
                           Cut { "only vocals", { 1, 0, 0, 0, 1 } } })
    {
        const double from = 58.0, secs = 12.0;
        const auto mixed = frames (render (makeBuffer (true, 0.0), cut.gains, from, secs, false));
        const auto fastOnly = frames (render (makeBuffer (false, 0.0), cut.gains, from, secs, false));
        const auto neuralOnly = frames (render (wideBuffer(), cut.gains, from, secs, false));
        auto added = [&] (double at, double fromSec, const std::vector<double>& m,
                          const std::vector<double>& a, const std::vector<double>& b, double span = 0.02)
        { return worstNear (m, at, fromSec, span) - juce::jmax (worstNear (a, at, fromSec, span), worstNear (b, at, fromSec, span)); };
        const double inEdge = nStart / sr, outEdge = (nStart + nLen) / sr;
        std::cout << "  " << cut.name << ": added at fast->neural edge " << std::fixed << std::setprecision (1)
                  << added (inEdge, from, mixed, fastOnly, neuralOnly) << " dB, at neural->fast edge "
                  << added (outEdge, from, mixed, fastOnly, neuralOnly) << " dB";
        // Published while playing inside it, in real time.
        const double pFrom = 62.0, pSecs = 4.0, publishAt = 2.0;
        const auto pub = frames (render (makeBuffer (true, juce::Time::getMillisecondCounterHiRes() + 1000.0 * publishAt),
                                         cut.gains, pFrom, pSecs, true));
        const auto pubFast = frames (render (makeBuffer (false, 0.0), cut.gains, pFrom, pSecs, false));
        const auto pubNeural = frames (render (wideBuffer(), cut.gains, pFrom, pSecs, false));
        std::cout << ", published mid-play " << added (pFrom + publishAt + 0.05, pFrom, pub, pubFast, pubNeural, 0.15) << " dB\n";
    }
    return 0;
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    juce::StringArray args; for (int i = 1; i < argc; ++i) args.add (argv[i]);
    if (args.size() == 1 && args[0] == "--selftest") return selfTest();
    if (args.size() >= 2 && args[0] == "--neural-timing")
        return neuralTimingCheck (juce::File::getCurrentWorkingDirectory().getChildFile (args[1]),
                                  args.size() > 2 ? args[2].getDoubleValue() : 0.3, args.size() > 3 ? args[3].getDoubleValue() : 30.0,
                                  args.size() > 4 ? args[4].getDoubleValue() : 0.75, args.size() > 5 ? args[5].getDoubleValue() : 60.0);
    if (args.size() == 2 && args[0] == "--tier-seam-check")
        return tierSeamCheck (juce::File::getCurrentWorkingDirectory().getChildFile (args[1]));
    if (args.size() == 2 && args[0] == "--region-check")
        return regionCheck (juce::File::getCurrentWorkingDirectory().getChildFile (args[1]));
    if (args.size() >= 3 && args[0] == "--summarise")
    {
        juce::StringArray tsvs; for (int i = 2; i < args.size(); ++i) tsvs.add (args[i]);
        return summarise (juce::File (args[1]), tsvs);
    }
    if (args.size() < 2) { std::cerr << "usage: see the header of stemdeck_separation_check.cpp\n"; return 2; }
    const juce::File root (juce::File::getCurrentWorkingDirectory().getChildFile (args[0]));
    const juce::File rowsFile (juce::File::getCurrentWorkingDirectory().getChildFile (args[1]));
    juce::StringArray paths { "onnx", "stream", "rtss", "demucs", "scnet" };
    int maxTracks = 1 << 30, shardI = 0, shardN = 1; double playheadFraction = 0.5;
    juce::File work = root.getSiblingFile ("work");
    juce::String scnetCli, scnetModel, only;
    std::vector<std::pair<juce::String, SpectralStemSeparator::Tuning>> variants;
    for (int i = 2; i < args.size(); ++i)
    {
        const auto& a = args[i]; const auto v = i + 1 < args.size() ? args[i + 1] : juce::String();
        if (a == "--paths") { paths.clear(); paths.addTokens (v, ",", ""); ++i; }
        else if (a == "--tracks") { maxTracks = v.getIntValue(); ++i; }
        else if (a == "--only") { only = v; ++i; }
        else if (a == "--shard") { shardI = v.upToFirstOccurrenceOf ("/", false, false).getIntValue(); shardN = juce::jmax (1, v.fromFirstOccurrenceOf ("/", false, false).getIntValue()); ++i; }
        else if (a == "--work") { work = juce::File::getCurrentWorkingDirectory().getChildFile (v); ++i; }
        else if (a == "--scnet-cli") { scnetCli = v; ++i; }
        else if (a == "--scnet-model") { scnetModel = v; ++i; }
        else if (a == "--variant")
        {
            // name:key=val,key=val   (repeatable; runs as path "live4:name")
            SpectralStemSeparator::Tuning tu;
            if (! applyTune (tu, v.fromFirstOccurrenceOf (":", false, false))) return 2;
            variants.push_back ({ v.upToFirstOccurrenceOf (":", false, false), tu }); ++i;
        }
        else if (a == "--stream-playhead") { playheadFraction = juce::jlimit (0.0, 0.99, v.getDoubleValue()); ++i; }
        else { std::cerr << "unknown option " << a << "\n"; return 2; }
    }
    if (paths.contains ("scnet") && (scnetCli.isEmpty() || scnetModel.isEmpty())) paths.removeString ("scnet");

    juce::Array<juce::File> dirs;
    root.findChildFiles (dirs, juce::File::findDirectories, false);
    std::sort (dirs.begin(), dirs.end(), [] (const juce::File& a, const juce::File& b) { return a.getFileName() < b.getFileName(); });
    if (dirs.size() > maxTracks) dirs.resize (maxTracks);

    StemProvider provider;
    if (! rowsFile.existsAsFile())
        rowsFile.replaceWithText ("# track\tpath\tduration_s\twall_s\tsdr_d\tsdr_b\tsdr_o\tsdr_v\tglobal_d\tglobal_b\tglobal_o\tglobal_v\tgain_d\tgain_b\tgain_o\tgain_v\tbest_d\tbest_b\tbest_o\tbest_v\trecon_db\tvs_oneshot_db\tseam_db\tseam_ctl_db\tnote\n");
    for (int k = 0; k < dirs.size(); ++k)
    {
        if (k % shardN != shardI) continue;
        if (only.isNotEmpty() && ! dirs[k].getFileName().containsIgnoreCase (only)) continue;
        Track t;
        if (! loadTrack (dirs[k], t)) { std::cerr << "skip (unreadable): " << dirs[k].getFileName() << "\n"; continue; }
        if (t.rate != 44100.0) { std::cerr << "skip (not 44.1 kHz): " << t.name << "\n"; continue; }
        auto trackWork = work.getChildFile ("shard" + juce::String (shardI)).getChildFile (t.name);
        trackWork.createDirectory();
        std::cout << "[" << k + 1 << "/" << dirs.size() << "] " << t.name << " (" << juce::String (t.length / t.rate, 1) << " s)\n" << std::flush;
        PathResult oneShot;
        juce::StringArray runPaths;
        for (const auto& p : paths)
            if (p == "live4")
            {
                if (variants.empty()) runPaths.add ("live4:default");
                for (auto& [name, _] : variants) runPaths.add ("live4:" + name);
            }
            else runPaths.add (p);
        for (const auto& p : runPaths)
        {
            PathResult r;
            if (p == "onnx") r = runOnnx (provider, t, trackWork);
            else if (p == "stream") r = runStream (provider, t, trackWork, playheadFraction);
            else if (p == "rtss" || p == "rtss-ap") r = runRtss (t);
            else if (p.startsWith ("live4:"))
            {
                SpectralStemSeparator::Tuning tu;
                for (auto& [name, v] : variants) if ("live4:" + name == p) tu = v;
                r = runSpectral (t, tu);
            }
            else if (p == "demucs") r = runDemucs (provider, t, trackWork);
            else if (p == "scnet") r = runScnet (t, trackWork, scnetCli, scnetModel);
            else continue;
            if (! r.ok) { std::cout << "    " << p << ": FAILED " << r.message << "\n"; continue; }
            auto row = p == "rtss-ap" ? grade (allpassReferences (t), p, r) : grade (t, p, r);
            if (p == "stream") gradeSeams (row, t, r, oneShot.ok ? &oneShot : nullptr);
            std::cout << "    " << std::left << std::setw (7) << p.toStdString() << std::right << std::fixed << std::setprecision (2);
            for (int s = 0; s < kStems; ++s) std::cout << " " << kStemNames[s] << " " << row.sdr[(size_t) s];
            std::cout << "  rtf " << std::setprecision (3) << r.seconds / row.duration << std::setprecision (2)
                      << "  gain " << row.gainDb[0] << "/" << row.gainDb[1] << "/" << row.gainDb[2] << "/" << row.gainDb[3]
                      << "  sum " << row.reconDb;
            if (std::isfinite (row.vsOneShotDb)) std::cout << "  vs-one-shot " << row.vsOneShotDb << " seam " << row.seamExcessDb << "/" << row.seamControlDb;
            if (p.startsWith ("live4:")) std::cout << "  " << r.message;
            std::cout << "\n" << std::flush;
            rowsFile.appendText (rowToTsv (row) + "\n");
            if (p == "onnx") oneShot = std::move (r);
        }
        trackWork.deleteRecursively();
    }
    provider.shutdown();
    return 0;
}
