#include "LargeAudioBuffer.h"
#include "StemPrint.h"
#include "RealTimeStemSeparator.h"
#include "MasterFx.h"
#include "TimePitchEngine.h"
#include <cmath>
#include <cstring>

namespace stemdeck::stemprint
{
namespace
{
constexpr float  kSilent = 0.001f;        // -60 dB: below this a stem is not being heard
constexpr double kMergeGapSeconds = 0.5;  // a chop shorter than this stays one block
constexpr double kMinRegionSeconds = 0.05;

bool sameDrive (const DriveRecord& a, const DriveRecord& b) noexcept
{
    return a.track == b.track && a.play == b.play && a.keepPitch == b.keepPitch && a.synced == b.synced
        && a.loopOn == b.loopOn && a.slip == b.slip && a.original == b.original && a.directStems == b.directStems
        && a.stemPlugins == b.stemPlugins && a.stemFilter == b.stemFilter && a.stemSend == b.stemSend
        && a.tempo == b.tempo && a.pitch == b.pitch && a.rate == b.rate
        && a.syncOffset == b.syncOffset && a.loopIn == b.loopIn && a.loopOut == b.loopOut
        && a.stemPitch == b.stemPitch && a.stemGain == b.stemGain && a.trim == b.trim && a.level == b.level;
}
}

float DriveRecord::stemLevel (int displayStem) const noexcept
{
    if (! play) return 0.0f;
    const float full = stemGain[DeckPlayer::fullMixStem];
    const float own  = stemGain[(size_t) kPlayerLane[(size_t) displayStem]];
    // The original mix contains every stem. A live split scales the mix per stem;
    // separated files are added beside whatever is left of the mix.
    const float stem = original ? 1.0f : directStems ? full + own : full * own;
    return juce::jlimit (0.0f, 8.0f, stem * trim * level);
}

// ── Log ──────────────────────────────────────────────────────────────────────
void DriveLog::begin (double sampleRate)
{
    rateHz = sampleRate > 0.0 ? sampleRate : 48000.0;
    overflowed.store (false);
    collected = {};
    logging.store (true, std::memory_order_release);
    for (auto& lane : lanes)
    {
        lane.ring.resize ((size_t) kCapacity);
        lane.notes.resize ((size_t) kTrackNotes);
        lane.fifo.reset(); lane.noteFifo.reset();
        lane.hasBase = lane.previousSynced = false;
        lane.lastTrack = 0; lane.previousSamples = 0;
    }
}

void DriveLog::note (int deck, DriveRecord r, int n, const DeckPlayer::LoadedAudio* track) noexcept
{
    if (! juce::isPositiveAndBelow (deck, kDecks) || n <= 0) return;
    auto& lane = lanes[(size_t) deck];
    if (lane.ring.empty()) return;

    r.track = track != nullptr ? track->identity : 0;
    if (r.track != lane.lastTrack && track != nullptr)
    {
        const auto scope = lane.noteFifo.write (1);
        if (scope.blockSize1 == 0) overflowed.store (true, std::memory_order_relaxed);
        else
        {
            auto& note = lane.notes[(size_t) scope.startIndex1];
            note.id = r.track;
            const char* path = track->path.toRawUTF8();
            const size_t bytes = std::strlen (path);
            if (bytes >= note.path.size()) overflowed.store (true, std::memory_order_relaxed);
            else std::memcpy (note.path.data(), path, bytes + 1);
        }
    }
    lane.lastTrack = r.track;

    // Where the sync lock moves per output sample, measured rather than derived, so
    // a warped (variable tempo) grid is followed too.
    r.lockedRate = lane.hasBase && lane.base.synced ? lane.base.lockedRate
                 : track != nullptr ? r.tempo * track->sourceSampleRate / rateHz : 1.0;
    if (r.synced && lane.previousSynced && lane.previousSamples > 0)
    {
        const double measured = (r.locked - lane.previousLocked) / lane.previousSamples;
        if (measured > 0.0 && measured < 16.0) r.lockedRate = measured;
    }
    lane.previousSynced = r.synced; lane.previousLocked = r.locked; lane.previousSamples = n;

    bool emit = marking || ! lane.hasBase || ! sameDrive (r, lane.base) || r.seek >= 0.0;
    if (! emit && r.play)
    {
        const double elapsed = (double) (r.sample - lane.base.sample);
        // A heartbeat lets the printer correct itself where the live player waited on
        // disk or on a stem that was still being separated.
        emit = elapsed >= rateHz * 0.5
            || (r.synced && std::abs (r.locked - (lane.base.locked + lane.base.lockedRate * elapsed)) > 0.05);
    }
    if (! emit) return;
    const auto scope = lane.fifo.write (1);
    if (scope.blockSize1 == 0) { overflowed.store (true, std::memory_order_relaxed); return; }
    lane.ring[(size_t) scope.startIndex1] = r;
    lane.base = r;
    lane.hasBase = true;
}

void DriveLog::drain()
{
    for (int deck = 0; deck < kDecks; ++deck)
    {
        auto& lane = lanes[(size_t) deck];
        {
            const auto scope = lane.noteFifo.read (lane.noteFifo.getNumReady());
            scope.forEach ([&] (int i) { collected.tracks[lane.notes[(size_t) i].id] = juce::String::fromUTF8 (lane.notes[(size_t) i].path.data()); });
        }
        const auto scope = lane.fifo.read (lane.fifo.getNumReady());
        scope.forEach ([&] (int i) { collected.decks[(size_t) deck].push_back (lane.ring[(size_t) i]); });
    }
}

void DriveLog::noteChainAtStart (int deck, int displayStem, HostGraph::PrintChain chain)
{
    if (juce::isPositiveAndBelow (deck, kDecks) && juce::isPositiveAndBelow (displayStem, kStems))
        collected.chains[(size_t) deck][(size_t) displayStem].atStart = std::move (chain);
}

void DriveLog::noteStemTier (int deck, int tier, const juce::String& path)
{
    if (! juce::isPositiveAndBelow (deck, kDecks)) return;
    collected.tierAtStart[(size_t) deck] = tier;
    collected.tierPath[(size_t) deck] = path;
}

void DriveLog::noteInsert (int deck, int displayStem, InsertMove move)
{
    if (! isLogging() || ! juce::isPositiveAndBelow (deck, kDecks) || ! juce::isPositiveAndBelow (displayStem, kStems)) return;
    collected.chains[(size_t) deck][(size_t) displayStem].moves.push_back (move);
}

DriveLog::Take DriveLog::finish()
{
    logging.store (false, std::memory_order_release);
    drain();
    collected.complete = ! overflowed.load();
    return std::exchange (collected, {});
}

void DriveLog::dropBefore (juce::int64 sample)
{
    for (auto& records : collected.decks)
        records.erase (records.begin(), std::find_if (records.begin(), records.end(), [sample] (const DriveRecord& r) { return r.sample >= sample; }));
}

DriveLog::Take DriveLog::window (juce::int64 from, juce::int64 length)
{
    drain();
    Take out;
    out.tracks = collected.tracks;
    out.complete = ! overflowed.load();
    for (size_t deck = 0; deck < collected.decks.size(); ++deck)
        for (auto r : collected.decks[deck])
            if (r.sample >= from && r.sample < from + length)
            {
                r.sample -= from;
                out.decks[deck].push_back (r);
            }
    return out;
}

// ── Level curves ─────────────────────────────────────────────────────────────
float levelAt (const Curve& c, double t, float fallback)
{
    if (c.empty()) return fallback;
    if (t <= c.front().first) return c.front().second;
    if (t >= c.back().first) return c.back().second;
    const auto next = std::upper_bound (c.begin(), c.end(), t, [] (double s, const auto& p) { return s < p.first; });
    const auto& b = *next; const auto& a = *(next - 1);
    return juce::jmap ((float) ((t - a.first) / juce::jmax (1.0e-9, b.first - a.first)), a.second, b.second);
}

void appendStep (Curve& c, double t, float value, double glide)
{
    if (! c.empty())
    {
        if (std::abs (c.back().second - value) < 1.0e-6f) return;
        if (t - c.back().first > glide) c.emplace_back (t - glide, c.back().second);
    }
    c.emplace_back (t, value);
}

// A stem's level as live plays it: a change told at t glides there linearly over
// DeckPlayer::kStemGainGlideSeconds, starting at t (the block it lands in).
static void appendGlide (Curve& c, double t, float value)
{
    constexpr double glide = DeckPlayer::kStemGainGlideSeconds;
    if (! c.empty())
    {
        if (std::abs (c.back().second - value) < 1.0e-6f) return;
        // Start from where the last glide had got to by t, so a change mid-glide is exact.
        const float now = levelAt (c, t);
        while (! c.empty() && c.back().first > t) c.pop_back();
        if (c.empty() || c.back().first < t) c.emplace_back (t, now);
    }
    c.emplace_back (t + glide, value);
}

std::vector<Region> regionsFor (const std::vector<DriveRecord>& drive, const std::map<std::uint32_t, juce::String>& tracks,
                                double sampleRate, juce::int64 length)
{
    constexpr double kGlide = DeckPlayer::kStemGainGlideSeconds;
    std::vector<Region> out;
    if (sampleRate <= 0.0) return out;
    // Moments the material itself breaks: a new track, a (re)start, or a jump.
    std::vector<double> breaks { 0.0 };
    for (size_t i = 1; i < drive.size(); ++i)
        if (drive[i].play && (! drive[i - 1].play || drive[i].track != drive[i - 1].track || drive[i].seek >= 0.0))
            breaks.push_back ((double) drive[i].sample / sampleRate);
    breaks.push_back ((double) length / sampleRate);
    for (int stem = 0; stem < kStems; ++stem)
    {
        std::vector<Region> found;
        std::uint32_t openTrack = 0;
        double silentSince = -1.0;
        bool silentWhilePlaying = false;   // switched off mid-play: live glided out
        bool open = false;
        std::vector<bool> glidedOut;       // per found region
        auto close = [&] (double t, bool glided)
        {
            if (! open) return;
            found.back().end = glided ? juce::jmin (t + kGlide, (double) length / sampleRate) : t;
            glidedOut.back() = glided;
            open = false; silentSince = -1.0;
        };
        for (size_t i = 0; i < drive.size(); ++i)
        {
            const auto& r = drive[i];
            if (r.sample >= length) break;
            const double t = (double) r.sample / sampleRate;
            const float level = r.stemLevel (stem);
            const bool heard = level > kSilent && r.track != 0;   // 0: Play on, but no song
            if (open && silentSince >= 0.0 && (! heard || t - silentSince > kMergeGapSeconds) && t - silentSince > kMergeGapSeconds)
                close (silentSince, silentWhilePlaying);
            if (open && r.track != openTrack) close (silentSince >= 0.0 ? silentSince : t, false);
            if (heard && ! open)
            {
                Region region; region.stem = stem; region.start = t;
                if (const auto it = tracks.find (r.track); it != tracks.end())
                    region.label = juce::File (it->second).getFileNameWithoutExtension();
                // Switched on mid-play (the same track was playing, the stem silent): live
                // glided in from nothing. A start, a load or a jump does not glide.
                const bool glidesIn = i > 0 && r.play && drive[i - 1].play && drive[i - 1].track == r.track
                                      && r.seek < 0.0 && drive[i - 1].stemLevel (stem) <= kSilent;
                if (glidesIn) region.curve.emplace_back (t, drive[i - 1].stemLevel (stem));
                found.push_back (std::move (region));
                glidedOut.push_back (false);
                openTrack = r.track; open = true; silentSince = -1.0;
            }
            if (open)
            {
                appendGlide (found.back().curve, t, level);
                if (! heard && silentSince < 0.0) { silentSince = t; silentWhilePlaying = r.play; }
                if (heard) silentSince = -1.0;
            }
        }
        const double end = (double) length / sampleRate;
        close (silentSince >= 0.0 ? silentSince : end, silentSince >= 0.0 && silentWhilePlaying);

        for (size_t n = 0; n < found.size(); ++n)
        {
            auto& r = found[n];
            const bool glided = glidedOut[n];
            if (r.end - r.start < kMinRegionSeconds) continue;
            r.from = r.start; r.until = r.end;
            for (const double b : breaks) { if (b <= r.start + 1.0e-6) r.from = juce::jmin (r.start, b);
                                            if (b >= r.end - 1.0e-6) { r.until = juce::jmax (r.end, b); break; } }
            auto& c = r.curve;
            // Keep only what belongs to the block, and leave its edges at the level it
            // really had: the block's own edge is the cut, so a hard stop must not
            // also carry a 30 ms slide to nothing.
            // A stem switched off mid-play keeps the glide live played, to the block's end.
            const bool endsSilent = ! c.empty() && c.back().second <= kSilent;
            while (c.size() > 1 && c.back().first > r.end + (glided ? 1.0e-6 : -1.0e-9)) c.pop_back();
            if (c.size() > 1 && endsSilent && r.end - c.back().first > 0.05) c.emplace_back (r.end, c.back().second);

            float held = 0.0f;
            for (const auto& p : c) if (p.first >= r.end - 45.0) held = juce::jmax (held, p.second);
            double t = r.end;
            for (size_t i = c.size(); i-- > 0;) if (c[i].second >= held * 0.9f) { t = i + 1 == c.size() ? r.end : c[i].first; break; }
            r.tail = r.end - t;
            held = 0.0f;
            for (const auto& p : c) if (p.first <= r.start + 45.0) held = juce::jmax (held, p.second);
            t = r.start;
            for (const auto& p : c) if (p.second >= held * 0.9f) { t = p.first; break; }
            r.head = juce::jmax (0.0, t - r.start);
            // Fades shorter than 50 ms are not kept as performed fades, except the live
            // glide of a switch, which an extended block carries to its new end.
            const bool glidedIn = c.size() > 1 && c.front().first <= r.start + 1.0e-9 && c.front().second <= kSilent;
            if (r.tail < 0.05 && ! glided) r.tail = 0.0;
            if (r.head < 0.05 && ! glidedIn) r.head = 0.0;
            if (r.head + r.tail > r.end - r.start) r.head = juce::jmax (0.0, r.end - r.start - r.tail);
            out.push_back (std::move (r));
        }
    }
    return out;
}

Curve levelForTrim (const Region& r, double trimStart, double trimEnd)
{
    if (r.curve.empty() || trimEnd <= trimStart) return { { trimStart, 1.0f } };
    const double startShift = trimStart - r.start, endShift = trimEnd - r.end;
    if (std::abs (startShift) < 1.0e-6 && std::abs (endShift) < 1.0e-6) return r.curve;

    const double bodyStart = r.start + r.head, bodyEnd = juce::jmax (bodyStart, r.end - r.tail);
    const double newBodyStart = juce::jmin (trimEnd, bodyStart + startShift);
    const double newBodyEnd = juce::jmax (newBodyStart, bodyEnd + endShift);
    // Level of the performance at a moment, held past either end of its body.
    const auto body = [&] (double t) { return levelAt (r.curve, juce::jlimit (bodyStart, bodyEnd, t)); };
    const auto scale = [] (float now, float then) { return then > 1.0e-5f ? now / then : 1.0f; };

    Curve out;
    if (r.head > 0.0)
    {
        const float k = scale (body (newBodyStart), body (bodyStart));
        for (const auto& [t, v] : r.curve)
            if (t < bodyStart) out.emplace_back (t + startShift, v * k);
    }
    out.emplace_back (newBodyStart, body (newBodyStart));
    for (const auto& p : r.curve)
        if (p.first > juce::jmax (bodyStart, newBodyStart) && p.first < juce::jmin (bodyEnd, newBodyEnd)) out.push_back (p);
    if (newBodyEnd > newBodyStart)
    {
        if (newBodyEnd > bodyEnd && bodyEnd > newBodyStart) out.emplace_back (bodyEnd, body (bodyEnd));
        out.emplace_back (newBodyEnd, body (newBodyEnd));
    }
    if (r.tail > 0.0)
    {
        const float k = scale (body (newBodyEnd), body (bodyEnd));
        for (const auto& [t, v] : r.curve)
            if (t > bodyEnd) out.emplace_back (t + endShift, v * k);
    }
    std::stable_sort (out.begin(), out.end(), [] (const auto& a, const auto& b) { return a.first < b.first; });
    return out;
}

Region sliced (const Region& r, double trimStart, double trimEnd, double cutStart, double cutEnd)
{
    const auto level = levelForTrim (r, trimStart, trimEnd);
    const double shiftedHead = r.head > 0.0 ? trimStart + r.head : trimStart;
    const double shiftedTail = r.tail > 0.0 ? trimEnd - r.tail : trimEnd;
    Region out = r;
    out.start = cutStart; out.end = cutEnd;
    out.head = juce::jlimit (0.0, cutEnd - cutStart, shiftedHead - cutStart);
    out.tail = juce::jlimit (0.0, cutEnd - cutStart - out.head, cutEnd - shiftedTail);
    out.curve.clear();
    out.curve.emplace_back (cutStart, levelAt (level, cutStart));
    for (const auto& p : level) if (p.first > cutStart && p.first < cutEnd) out.curve.push_back (p);
    out.curve.emplace_back (cutEnd, levelAt (level, cutEnd));
    return out;
}

// ── Hosted inserts ───────────────────────────────────────────────────────────
InsertChain::~InsertChain()
{
    graph.releaseResources();
    graph.clear();
}

bool InsertChain::prepare (std::vector<std::unique_ptr<juce::AudioProcessor>> processors, const HostGraph::PrintChain& chain,
                           double sampleRate, int blockSize)
{
    using IO = juce::AudioProcessorGraph::AudioGraphIOProcessor;
    constexpr int channels = 2;
    graph.setPlayConfigDetails (channels, channels, sampleRate, blockSize);
    const auto input = graph.addNode (std::make_unique<IO> (IO::audioInputNode));
    for (size_t i = 0; i < processors.size(); ++i)
    {
        if (processors[i] == nullptr) return false;
        processors[i]->setNonRealtime (true);
        auto node = graph.addNode (std::move (processors[i]));
        if (node == nullptr) return false;
        // Bypass goes through a tap, as live, never the plug-in's own bypass.
        auto tap = std::make_unique<HostGraph::BypassTap> (channels);
        tap->setBypassed (i < chain.inserts.size() && chain.inserts[i].bypassed);
        auto tapNode = graph.addNode (std::move (tap));
        if (tapNode == nullptr) return false;
        nodes.push_back (node);
        taps.push_back (tapNode);
    }
    const auto output = graph.addNode (std::make_unique<IO> (IO::audioOutputNode));
    if (input == nullptr || output == nullptr) return false;
    HostGraph::wireChain (graph, input, nodes, taps, output, channels);
    graph.setNonRealtime (true);
    graph.prepareToPlay (sampleRate, blockSize);
    // A plug-in whose latency follows its settings may report it only once it runs: a
    // fresh copy with the take-start state restored can still report its default. Run
    // silence until each insert reports what it did live at take start (up to 2 s), then
    // let the graph follow, so the print is delayed and compensated as the take was.
    const auto behind = [this, &chain]
    {
        for (size_t i = 0; i < nodes.size() && i < chain.inserts.size(); ++i)
            if (chain.inserts[i].latency >= 0 && nodes[i]->getProcessor()->getLatencySamples() != chain.inserts[i].latency) return true;
        return false;
    };
    if (behind())
    {
        juce::AudioBuffer<float> silence (channels, blockSize);
        juce::MidiBuffer none;
        for (int block = 0; block * blockSize < (int) (2.0 * sampleRate) && behind(); ++block)
        {
            silence.clear();
            graph.processBlock (silence, none);
        }
        graph.rebuild();
        latencyWarmed = true;
    }
    latency = juce::jmax (0, graph.getLatencySamples());
    latencyMatches = ! behind();
    maxBlock = blockSize;
    dry.setSize (channels, blockSize);
    dryDelay.reserve (channels, latency, blockSize);
    mix = juce::jlimit (0.0f, 1.0f, chain.mix);
    bypassed = chain.bypassed;
    smoothedMix = bypassed ? 0.0f : mix;
    return true;
}

void InsertChain::apply (const InsertMove& move)
{
    using Kind = InsertMove::Kind;
    if (move.kind == Kind::chainMix)    { mix = juce::jlimit (0.0f, 1.0f, move.value); return; }
    if (move.kind == Kind::chainBypass) { bypassed = move.value > 0.5f; return; }
    if (! juce::isPositiveAndBelow (move.insert, (int) nodes.size()) || nodes[(size_t) move.insert] == nullptr) return;
    auto& node = *nodes[(size_t) move.insert];
    if (move.kind == Kind::insertBypass)
    {
        if (auto* tap = dynamic_cast<HostGraph::BypassTap*> (taps[(size_t) move.insert]->getProcessor()))
            tap->setBypassed (move.value > 0.5f);
        return;
    }
    // The same lookup HostGraph::setPluginParameterByStableId does live.
    auto* processor = node.getProcessor();
    if (processor == nullptr) return;
    const auto& parameters = processor->getParameters();
    juce::AudioProcessorParameter* match = nullptr;
    for (int i = 0; i < parameters.size() && match == nullptr; ++i)
        if (parameters[i] != nullptr && HostGraph::stableParameterId (*parameters[i], i) == move.stableId) match = parameters[i];
    if (match == nullptr && juce::isPositiveAndBelow (move.fallbackParameter, parameters.size())) match = parameters[move.fallbackParameter];
    if (match != nullptr) match->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, move.value));
}

void InsertChain::process (juce::AudioBuffer<float>& io, int n)
{
    // Mirrors HostGraph::processChain, block for block: the dry copy is delayed by
    // the chain latency, the chain runs even while bypassed, and bypass is a mix of 0.
    if (nodes.empty() || n <= 0 || n > maxBlock || io.getNumChannels() < 2) return;
    const float target = bypassed ? 0.0f : mix;
    juce::AudioBuffer<float> view (io.getArrayOfWritePointers(), 2, n);
    for (int c = 0; c < 2; ++c) dry.copyFrom (c, 0, view, c, 0, n);
    dryDelay.process (dry, 2, n, latency);
    if (faulted)
    {
        for (int c = 0; c < 2; ++c) view.copyFrom (c, 0, dry, c, 0, n);
        return;
    }
    midi.clear();
    graph.processBlock (view, midi);
    for (int c = 0; c < 2 && ! faulted; ++c)
        for (int i = 0; i < n; ++i)
            if (const float v = view.getSample (c, i); ! std::isfinite (v) || std::abs (v) > 32.0f) { faulted = true; break; }
    if (faulted)
    {
        for (int c = 0; c < 2; ++c) view.copyFrom (c, 0, dry, c, 0, n);
        return;
    }
    if (target < 0.9999f || smoothedMix < 0.9999f)
        for (int c = 0; c < 2; ++c)
        {
            auto* wet = view.getWritePointer (c);
            const auto* d = dry.getReadPointer (c);
            if (target <= 0.0f && smoothedMix <= 0.0f)
            {
                juce::FloatVectorOperations::copy (wet, d, n);
                continue;
            }
            for (int i = 0; i < n; ++i)
            {
                const float t = (float) (i + 1) / (float) n;
                const float m = smoothedMix + (target - smoothedMix) * t;
                wet[i] = wet[i] * m + d[i] * (1.0f - m);
            }
        }
    smoothedMix = target;
}

juce::String prepareInserts (HostGraph& host, const DriveLog::StemChain& stem, const HostGraph::PrintChain& atEnd,
                             double sampleRate, StemInserts& out)
{
    const auto& start = stem.atStart;
    out = {};
    if (start.inserts.empty() && atEnd.inserts.empty()) return {};
    juce::StringArray names;
    for (const auto& insert : (start.inserts.empty() ? atEnd : start).inserts) names.add (insert.name);
    const auto all = names.joinIntoString (", ");
    if (start.identity() != atEnd.identity())
        return all + " (the effects on this stem were changed during the take)";
    // Some plug-ins come up in one of two internal modes per instance, at random, and
    // stay there: Morph EQ opens at 31 or 49 samples of latency, and its two modes do
    // not sound the same, so a copy in the other mode than the live insert's printed
    // the take wrong (-63 dB against what was heard, -45 dB at a bypass). Running it
    // does not move it, so open a fresh copy until each insert reports the latency it
    // had live at take start. If none does, the last copy prints (close, not exact).
    constexpr int kCopyAttempts = 8;
    std::shared_ptr<InsertChain> chain;
    for (int attempt = 0; attempt < kCopyAttempts; ++attempt)
    {
        std::vector<std::unique_ptr<juce::AudioProcessor>> made;
        for (const auto& insert : start.inserts)
        {
            juce::String why;
            auto instance = host.createPrintInstance (insert, sampleRate, kPrintBlock, why);
            if (instance == nullptr) return insert.name + " (" + why + ")";
            made.push_back (std::move (instance));
        }
        chain = std::make_shared<InsertChain>();
        if (! chain->prepare (std::move (made), start, sampleRate, kPrintBlock))
            return all + " (could not be set up to print)";
        if (chain->latencyMatchesTake()) break;
    }
    out.chain = std::move (chain);
    out.moves = stem.moves;
    std::stable_sort (out.moves.begin(), out.moves.end(), [] (const auto& a, const auto& b) { return a.sample < b.sample; });
    return {};
}

// ── Printer ──────────────────────────────────────────────────────────────────
namespace
{
std::shared_ptr<DeckPlayer::LoadedAudio> decode (juce::AudioFormatManager& formats, const juce::File& file)
{
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr || reader->lengthInSamples < 2 || reader->lengthInSamples > std::numeric_limits<int>::max()) return {};
    auto audio = std::make_shared<DeckPlayer::LoadedAudio>();
    stemdeck::largebuf::allocate (audio->audio, audio->audioPages, (int) juce::jmin (2u, reader->numChannels), (int) reader->lengthInSamples);
    if (! reader->read (&audio->audio, 0, (int) reader->lengthInSamples, 0, true, true)) return {};
    audio->sourceSampleRate = reader->sampleRate > 0.0 ? reader->sampleRate : 44100.0;
    audio->logicalLengthSamples = reader->lengthInSamples;
    audio->path = file.getFullPathName();
    return audio;
}
}

bool stemsReadable (const TrackFiles& files)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const auto seconds = [&formats] (const juce::File& f)
    {
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (f));
        return reader != nullptr && reader->sampleRate > 0.0 ? (double) reader->lengthInSamples / reader->sampleRate : -1.0;
    };
    const double song = seconds (files.original);
    for (const auto& f : files.stems)
        if (const double s = seconds (f); s <= 0.0 || (song > 0.0 && std::abs (s - song) > 0.05)) return false;
    return true;
}

bool renderStem (const RenderSpec& spec, int stem, const juce::File& destination,
                 const std::function<bool()>& cancelled, const std::function<void (float)>& progress, juce::String* why)
{
    const auto fail = [why] (const juce::String& reason) { if (why != nullptr) *why = reason; return false; };
    constexpr int kBlock = kPrintBlock;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();

    juce::TemporaryFile temporary (destination);
    std::unique_ptr<juce::AudioFormatWriter> writer;
    {
        std::unique_ptr<juce::OutputStream> stream (temporary.getFile().createOutputStream());
        if (stream == nullptr) return fail ("cannot write in " + destination.getParentDirectory().getFullPathName());
        juce::FlacAudioFormat flac;
        writer = flac.createWriterFor (stream, juce::AudioFormatWriterOptions{}
            .withSampleRate (spec.sampleRate).withNumChannels (2).withBitsPerSample (24).withQualityOptionIndex (0));
        if (writer == nullptr) return fail ("cannot start " + destination.getFileName());
    }

    DeckPlayer player;
    player.prepare (spec.sampleRate, kBlock, 2);
    // Fast tier only. Its lanes are corrections over the song (DeckPlayer::
    // playbackLaneGain: song + (gain - 1) x component), so no setting plays one stem
    // alone. The print plays the song with this stem's lane at gain 2 and subtracts
    // the song at unity (an exact bypass) from a second player driven the same way.
    DeckPlayer reference;
    bool fastTier = false;
    juce::AudioBuffer<float> referenceSink (2, kBlock), referenceClean (2, kBlock);
    RealTimeStemSeparator splitter;
    splitter.prepare (spec.sampleRate, kBlock);
    MasterFx effects;                                      // the filter and send a stem had live
    effects.prepare (spec.sampleRate, kBlock, 2);
    juce::AudioBuffer<float> sink (2, kBlock), clean (2, kBlock), output (2, kBlock), scratch (6, kBlock);

    DriveRecord cur;
    bool running = false, freeRunning = false, useSplit = false, haveTrack = false;
    std::uint32_t loadedTrack = 0;
    double referenceRate = 44100.0, sourceLength = 0.0;
    size_t next = 0;
    juce::int64 pos = 0;

    // A hosted chain delays the stem by its latency. Live, the other stems wait for it;
    // here the print runs that much past the take and drops the front, so it stays on
    // the take's grid with the dry stems and the clean recording.
    const bool whole = stem == kWholeChannel;
    player.setStemAloneRender (! whole);   // one stem: its pitch through Rubber Band (DeckPlayer.cpp)
    if (! whole && ! juce::isPositiveAndBelow (stem, kStems)) return false;
    static const std::vector<InsertMove> noMoves;
    auto* inserts = whole ? nullptr : spec.inserts[(size_t) stem].chain.get();
    const auto& moves = whole ? noMoves : spec.inserts[(size_t) stem].moves;
    size_t nextMove = 0;
    const juce::int64 latency = inserts != nullptr ? inserts->latencySamples() : 0;
    const juce::int64 total = spec.length + latency;
    juce::int64 written = 0;

    while (pos < total)
    {
        if (cancelled && cancelled()) return false;
        for (; inserts != nullptr && nextMove < moves.size() && moves[nextMove].sample <= pos; ++nextMove)
            inserts->apply (moves[nextMove]);
        for (; next < spec.drive.size() && spec.drive[next].sample <= pos; ++next)
        {
            const auto& r = spec.drive[next];
            if (r.continued)
            {
                // Re-drive: the master tempo stepped inside a block. Same instruction, new speed.
                if (running && ! freeRunning && r.track == cur.track)
                {
                    cur.tempo = r.tempo; cur.pitch = r.pitch; cur.rate = r.rate; cur.keepPitch = r.keepPitch;
                    cur.locked = r.locked; cur.lockedRate = r.lockedRate; cur.sample = r.sample;
                }
                continue;
            }
            if (! r.play) { if (running) freeRunning = true; continue; }
            const bool starting = ! running || freeRunning || r.track != loadedTrack;
            if (r.track != loadedTrack)
            {
                loadedTrack = r.track;
                haveTrack = false;
                for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane) { player.setStemAudio (lane, nullptr); reference.setStemAudio (lane, nullptr); }
                fastTier = false;
                if (const auto it = spec.tracks.find (r.track); it != spec.tracks.end())
                {
                    const auto& files = it->second;
                    if (whole)
                    {
                        // The channel as the deck had it: the song, and every stem on its lane.
                        if (! files.separated || files.fastTier) return false;
                        auto song = decode (formats, files.original);
                        if (song == nullptr) return fail ("cannot read " + files.original.getFileName());
                        referenceRate = song->sourceSampleRate;
                        sourceLength = (double) song->numSourceSamples();
                        player.setLoadedAudio (song);
                        for (int s = 0; s < kStems; ++s)
                        {
                            auto lane = decode (formats, files.stems[(size_t) s]);
                            if (lane == nullptr) return fail ("cannot read " + files.stems[(size_t) s].getFullPathName());
                            player.setStemAudio (kPlayerLane[(size_t) s], lane);
                        }
                        useSplit = false;
                    }
                    else
                    {
                    useSplit = ! files.separated && ! files.fastTier;
                    const auto& source = files.separated ? files.stems[(size_t) stem] : files.original;
                    auto audio = decode (formats, source);
                    if (audio == nullptr) return fail ("cannot read " + source.getFullPathName());
                    referenceRate = audio->sourceSampleRate;
                    sourceLength = (double) audio->numSourceSamples();
                    if (useSplit) { player.setLoadedAudio (audio); splitter.reset(); }
                    else if (files.fastTier)
                    {
                        // The fast tier as the deck had it (MainPluginProcessor::
                        // installFastStemLanes): empty fast-tier lanes over the song. The
                        // player fills the windows near its playhead from the file
                        // (fillFastTierOffline), with the function live playback used.
                        player.setLoadedAudio (audio);
                        if (! fastTier) reference.prepare (spec.sampleRate, kBlock, 2);
                        reference.setLoadedAudio (audio);
                        fastTier = true;
                        auto buffer = std::make_shared<ProgressiveStemBuffer>();
                        buffer->sampleRate = audio->sourceSampleRate;
                        buffer->fastTier = true;
                        buffer->finalise();
                        for (int lane = DeckPlayer::drumsStem; lane < DeckPlayer::numStemLanes; ++lane)
                        {
                            auto empty = std::make_shared<DeckPlayer::LoadedAudio>();
                            empty->audio.setSize (2, 1); empty->audio.clear();
                            empty->logicalLengthSamples = audio->numSourceSamples();
                            empty->sourceSampleRate = audio->sourceSampleRate;
                            empty->progressive = buffer;
                            empty->progressiveStem = lane - 1;
                            empty->originalMix = audio;
                            empty->displayName = DeckPlayer::stemLaneLabel (lane);
                            player.setStemAudio (lane, empty);
                            reference.setStemAudio (lane, std::move (empty));
                        }
                        player.setOfflineReads (true);
                        reference.setOfflineReads (true);
                    }
                    else
                    {
                        // The player's clock is the ORIGINAL file's rate and length. Stand in
                        // for it with its dimensions only; it is never read.
                        std::unique_ptr<juce::AudioFormatReader> original (formats.createReaderFor (files.original));
                        auto clock = std::make_shared<DeckPlayer::LoadedAudio>();
                        clock->audio.setSize (2, 2); clock->audio.clear();
                        clock->sourceSampleRate = original != nullptr && original->sampleRate > 0.0 ? original->sampleRate : audio->sourceSampleRate;
                        clock->logicalLengthSamples = original != nullptr ? original->lengthInSamples : audio->numSourceSamples();
                        referenceRate = clock->sourceSampleRate;
                        sourceLength = (double) clock->logicalLengthSamples;
                        player.setLoadedAudio (clock);
                        player.setStemAudio (kPlayerLane[(size_t) stem], audio);
                    }
                    }
                    haveTrack = true;
                }
            }
            for (auto* pl : { &player, &reference })
            {
                if (pl == &reference && ! fastTier) continue;
                pl->setLoopRegion (r.loopIn, r.loopOut);
                pl->setLoopActive (r.loopOn);
                pl->setSlipEnabled (r.slip);
            }
            if (starting || (! r.synced && r.seek < 0.0
                             && std::abs (player.getPlayheadReferenceSamples() - r.position) > referenceRate * 0.03))
            {
                player.resumeAt (r.position, r.syncOffset);
                if (fastTier) reference.resumeAt (r.position, r.syncOffset);
            }
            if (r.seek >= 0.0) { player.seekToSamples (r.seek); if (fastTier) reference.seekToSamples (r.seek); }
            cur = r; running = true; freeRunning = false;
        }

        juce::int64 until = juce::jmin (total, pos + kBlock);
        if (next < spec.drive.size()) until = juce::jmin (until, juce::jmax (pos + 1, spec.drive[next].sample));
        if (inserts != nullptr && nextMove < moves.size()) until = juce::jmin (until, juce::jmax (pos + 1, moves[nextMove].sample));
        const int n = (int) (until - pos);
        output.clear();
        if (running && haveTrack && freeRunning && ! cur.loopOn
            && player.getPlayheadReferenceSamples() + 2.0 * kBlock * cur.tempo * referenceRate / spec.sampleRate >= sourceLength)
            running = false;                                // the track ran out; do not wrap round
        if (running && haveTrack)
        {
            BeatSyncEngine::PlaybackPlan plan;
            plan.syncEnabled = plan.hasLockedSourcePosition = cur.synced && ! freeRunning;
            plan.tempoRatio = cur.tempo;
            plan.lockedSourcePositionSamples = cur.locked + cur.lockedRate * (double) (pos - cur.sample);
            TimePitchDecision decision;
            decision.tempoRatio = cur.tempo; decision.pitchRatio = cur.pitch;
            decision.sourceRateMultiplier = cur.rate; decision.pitchPreservingActive = cur.keepPitch;
            std::array<float, DeckPlayer::numStemLanes> gains {}, pitches {};
            float trimDb = 0.0f;
            if (whole)
            {
                // The lane gains the deck had (DriveRecord::stemLevel's rules), and its trim:
                // the clean recording is taken after the trim.
                const float full = cur.stemGain[DeckPlayer::fullMixStem];
                if (cur.original) gains[DeckPlayer::fullMixStem] = 1.0f;
                else if (cur.directStems) gains = cur.stemGain;
                else for (const int lane : kPlayerLane) gains[(size_t) lane] = full * cur.stemGain[(size_t) lane];
                pitches = cur.stemPitch;
                trimDb = juce::Decibels::gainToDecibels (cur.trim, -60.0f);
            }
            else gains[(size_t) (useSplit ? (int) DeckPlayer::fullMixStem : kPlayerLane[(size_t) stem])] = 1.0f;
            if (! useSplit && ! whole) pitches = cur.stemPitch;
            if (fastTier)
            {
                // Song + this component, minus the song: the component, through the same path.
                std::array<float, DeckPlayer::numStemLanes> unity {};
                unity.fill (1.0f);
                gains = unity;
                gains[(size_t) kPlayerLane[(size_t) stem]] = 2.0f;
                referenceSink.clear(); referenceClean.clear();
                reference.process (referenceSink, 0, n, true, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f,
                                   decision, unity, pitches, plan, &referenceClean);
            }
            sink.clear(); clean.clear();
            player.process (sink, 0, n, true, trimDb, 1.0f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f,
                            decision, gains, pitches, plan, &clean);
            if (fastTier)
                for (int c = 0; c < 2; ++c) clean.addFrom (c, 0, referenceClean, c, 0, n, -1.0f);
            if (useSplit)
            {
                float* out[8];
                const int lane = kPlayerLane[(size_t) stem] - DeckPlayer::drumsStem;
                for (int s = 0, spare = 0; s < 4; ++s)
                    for (int c = 0; c < 2; ++c) out[s * 2 + c] = s == lane ? output.getWritePointer (c) : scratch.getWritePointer (spare++);
                splitter.process (clean.getReadPointer (0), clean.getReadPointer (1), n,
                                  out[0], out[1], out[2], out[3], out[4], out[5], out[6], out[7]);
            }
            else for (int c = 0; c < 2; ++c) output.copyFrom (c, 0, clean, c, 0, n);
            if (! whole)
            {
                const auto lane = (size_t) kPlayerLane[(size_t) stem];
                juce::AudioBuffer<float> view (output.getArrayOfWritePointers(), 2, n);
                effects.process (view, cur.stemFilter[lane], cur.stemSend[lane]);
            }
        }
        // Live, the chain runs whenever the stems are split, silence included (a tail
        // rings out after a stop), and not at all while the original mix plays.
        if (inserts != nullptr && ! (running && haveTrack && cur.original))
        {
            juce::AudioBuffer<float> view (output.getArrayOfWritePointers(), 2, n);
            inserts->process (view, n);
        }
        output.applyGain (0, n, kHeadroom);
        const int drop = (int) juce::jlimit ((juce::int64) 0, (juce::int64) n, latency - pos);
        const int keep = (int) juce::jmin ((juce::int64) (n - drop), spec.length - written);
        if (keep > 0 && ! writer->writeFromAudioSampleBuffer (output, drop, keep)) return fail ("cannot write " + destination.getFileName() + " (is the disk full?)");
        written += juce::jmax (0, keep);
        pos = until;
        if (progress) progress ((float) ((double) pos / (double) total));
    }
    writer.reset();
    return temporary.overwriteTargetFileWithTemporary() || fail ("cannot replace " + destination.getFileName());
}

// ── One block's performed level, as text inside the project ──────────────────
std::shared_ptr<const ChannelTake> channelTakeFor (const std::vector<DriveRecord>& drive, const std::vector<Region>& regions,
                                                   const juce::File& source, double sampleRate, juce::int64 length)
{
    if (sampleRate <= 0.0 || ! source.existsAsFile()) return {};
    auto out = std::make_shared<ChannelTake>();
    out->source = source.getFullPathName();
    const double end = (double) length / sampleRate;
    double plainFrom = 0.0;
    bool plain = true;
    for (const auto& r : drive)
    {
        if (r.sample >= length) break;
        const double t = (double) r.sample / sampleRate;
        appendStep (out->level, t, r.level);   // the same glide the stem blocks get
        // The same test TrackDeckBody makes before it runs the stem effects.
        bool effects = r.play && ! r.original && r.stemPlugins;
        for (size_t lane = DeckPlayer::drumsStem; lane < r.stemFilter.size() && r.play && ! r.original; ++lane)
            effects = effects || std::abs (r.stemFilter[lane] - 0.5f) > 0.005f || r.stemSend[lane] > 0.0005f;
        if (plain && effects) { if (t > plainFrom) out->plain.emplace_back (plainFrom, t); plain = false; }
        if (! plain && ! effects) { plainFrom = t; plain = true; }
    }
    if (plain && end > plainFrom) out->plain.emplace_back (plainFrom, end);
    for (const auto& r : regions)
        if (juce::isPositiveAndBelow (r.stem, kStems)) out->performed[(size_t) r.stem].emplace_back (r.start, r.end);
    for (auto& spans : out->performed) std::sort (spans.begin(), spans.end());
    return out;
}

namespace
{
juce::var spansToVar (const Spans& spans)
{
    juce::Array<juce::var> a;
    for (const auto& [from, to] : spans) { a.add (from); a.add (to); }
    return a;
}
Spans spansFromVar (const juce::var& v)
{
    Spans out;
    if (const auto* a = v.getArray())
        for (int i = 0; i + 1 < a->size(); i += 2)
            if (const double from = (*a)[i], to = (*a)[i + 1]; std::isfinite (from) && std::isfinite (to) && to > from && from >= 0.0)
                out.emplace_back (from, to);
    std::sort (out.begin(), out.end());
    return out;
}
}

juce::String toText (const Region& r)
{
    juce::Array<juce::var> points;
    for (const auto& [t, v] : r.curve) { points.add (t); points.add ((double) v); }
    auto* o = new juce::DynamicObject();
    const juce::var holder (o);
    o->setProperty ("stem", r.stem);
    o->setProperty ("start", r.start); o->setProperty ("end", r.end);
    o->setProperty ("head", r.head);   o->setProperty ("tail", r.tail);
    o->setProperty ("from", r.from);   o->setProperty ("until", r.until);
    o->setProperty ("label", r.label); o->setProperty ("level", points);
    if (r.channel != nullptr)
    {
        auto* c = new juce::DynamicObject();
        const juce::var channel (c);
        juce::Array<juce::var> level;
        for (const auto& [t, v] : r.channel->level) { level.add (t); level.add ((double) v); }
        c->setProperty ("version", kChannelTakeVersion);
        c->setProperty ("source", r.channel->source);
        c->setProperty ("level", level);
        c->setProperty ("plain", spansToVar (r.channel->plain));
        juce::Array<juce::var> performed;
        for (const auto& spans : r.channel->performed) performed.add (spansToVar (spans));
        c->setProperty ("performed", performed);
        if (r.channel->redriveFile.isNotEmpty()) c->setProperty ("redrive", r.channel->redriveFile);
        o->setProperty ("channel", channel);
    }
    return juce::JSON::toString (holder, true);
}

std::shared_ptr<const Region> fromText (const juce::String& text)
{
    const auto v = juce::JSON::parse (text);
    if (! v.isObject()) return {};
    auto r = std::make_shared<Region>();
    const auto number = [&] (const char* name) { return (double) v.getProperty (name, 0.0); };
    r->stem = (int) v.getProperty ("stem", -1);
    r->start = number ("start"); r->end = number ("end"); r->head = number ("head"); r->tail = number ("tail");
    r->from = number ("from"); r->until = number ("until");
    r->label = v.getProperty ("label", {}).toString();
    for (const double value : { r->start, r->end, r->head, r->tail, r->from, r->until })
        if (! std::isfinite (value) || value < 0.0) return {};
    if (! juce::isPositiveAndBelow (r->stem, kStems) || r->end <= r->start || r->from > r->start || r->until < r->end
        || r->head + r->tail > r->end - r->start + 1.0e-6) return {};
    if (const auto* points = v.getProperty ("level", {}).getArray())
        for (int i = 0; i + 1 < points->size(); i += 2)
            if (const double t = (*points)[i], g = (*points)[i + 1]; std::isfinite (t) && std::isfinite (g))
                r->curve.emplace_back (t, juce::jlimit (0.0f, 8.0f, (float) g));
    std::stable_sort (r->curve.begin(), r->curve.end(), [] (const auto& x, const auto& y) { return x.first < y.first; });
    // A block saved before 2026-12-17 has no "channel": it exports from its prints, as
    // it always did. A version this build does not know is ignored the same way.
    if (const auto c = v.getProperty ("channel", {}); c.isObject() && (int) c.getProperty ("version", 0) == kChannelTakeVersion
                                                       && c.getProperty ("source", {}).toString().isNotEmpty())
    {
        auto channel = std::make_shared<ChannelTake>();
        channel->source = c.getProperty ("source", {}).toString();
        if (const auto* points = c.getProperty ("level", {}).getArray())
            for (int i = 0; i + 1 < points->size(); i += 2)
                if (const double t = (*points)[i], g = (*points)[i + 1]; std::isfinite (t) && std::isfinite (g))
                    channel->level.emplace_back (t, juce::jlimit (0.0f, 8.0f, (float) g));
        std::stable_sort (channel->level.begin(), channel->level.end(), [] (const auto& x, const auto& y) { return x.first < y.first; });
        channel->plain = spansFromVar (c.getProperty ("plain", {}));
        channel->redriveFile = c.getProperty ("redrive", {}).toString();
        if (const auto* performed = c.getProperty ("performed", {}).getArray())
            for (int s = 0; s < kStems && s < performed->size(); ++s) channel->performed[(size_t) s] = spansFromVar ((*performed)[s]);
        r->channel = std::move (channel);
    }
    return r;
}

// ── Re-drive ─────────────────────────────────────────────────────────────────
bool Redrive::wholeAvailable() const
{
    if (tracks.empty()) return false;
    for (const auto& [id, files] : tracks)
        if (! files.separated || files.fastTier) return false;
    return true;
}

namespace
{
// d(out)/d(in) at t: the map is straight between tempo steps, so a step just after t
// reads the segment t is in.
double slopeAt (const offline::TempoTimeMap& m, double t)
{
    constexpr double h = 1.0e-4;
    return juce::jmax (1.0e-6, (m.map (t + h) - m.map (t)) / h);
}
DriveRecord retimedRecord (DriveRecord r, const offline::TempoTimeMap& m, double sampleRate)
{
    const double t = (double) r.sample / sampleRate;
    const double slope = slopeAt (m, t);
    // The pitch as heard: key-locked, its pitch setting; at tape speed, its speed.
    const double heard = r.keepPitch ? (double) r.pitch : (double) r.rate;
    TimePitchRequest request;
    request.tempoRatio = (float) ((double) r.tempo / slope);
    request.pitchSemitones = (float) (12.0 * std::log2 (juce::jmax (1.0e-6, heard)));
    request.wantsPitchPreservation = true;
    const auto decision = TimePitchEngine::decide (request);
    r.tempo = decision.tempoRatio;
    r.pitch = decision.pitchRatio;
    r.rate = decision.sourceRateMultiplier;
    r.keepPitch = decision.pitchPreservingActive;
    r.lockedRate /= slope;
    r.sample = (juce::int64) std::llround (m.map (t) * sampleRate);
    return r;
}
}

std::vector<DriveRecord> retimed (const std::vector<DriveRecord>& in, const offline::TempoTimeMap& m, double sampleRate)
{
    std::vector<DriveRecord> out;
    out.reserve (in.size());
    for (size_t i = 0; i < in.size(); ++i)
    {
        out.push_back (retimedRecord (in[i], m, sampleRate));
        // A master tempo step between two instructions: the deck's speed changes there.
        const double from = (double) in[i].sample / sampleRate;
        const double to = i + 1 < in.size() ? (double) in[i + 1].sample / sampleRate : 1.0e12;
        for (const double step : m.breakpointsIn (from, to))
        {
            auto r = in[i];
            const auto at = (juce::int64) std::llround (step * sampleRate);
            r.locked += r.lockedRate * (double) (at - r.sample);
            r.sample = at;
            r.seek = -1.0;
            r.continued = true;
            out.push_back (retimedRecord (r, m, sampleRate));
        }
    }
    return out;
}

std::vector<InsertMove> retimed (const std::vector<InsertMove>& in, const offline::TempoTimeMap& m, double sampleRate)
{
    auto out = in;
    for (auto& move : out) move.sample = (juce::int64) std::llround (m.map ((double) move.sample / sampleRate) * sampleRate);
    return out;
}

RenderSpec redriveSpec (HostGraph& host, const Redrive& source, int stem, const offline::TempoTimeMap& m, juce::String& why)
{
    RenderSpec spec;
    why = {};
    spec.sampleRate = source.sampleRate;
    spec.drive = retimed (source.drive, m, source.sampleRate);
    spec.tracks = source.tracks;
    spec.length = (juce::int64) std::llround (m.map ((double) source.length / source.sampleRate) * source.sampleRate);
    if (stem == kWholeChannel)
    {
        if (! source.wholeAvailable()) why = "the channel played stems made from the mix";
        return spec;
    }
    if (! juce::isPositiveAndBelow (stem, kStems)) { why = "no such stem"; return spec; }
    const auto& chain = source.chains[(size_t) stem];
    if (source.chainPrinted[(size_t) stem] && ! chain.atStart.inserts.empty())
    {
        DriveLog::StemChain moved { chain.atStart, retimed (chain.moves, m, source.sampleRate) };
        why = prepareInserts (host, moved, chain.atStart, source.sampleRate, spec.inserts[(size_t) stem]);
    }
    return spec;
}

namespace
{
juce::var floats (const float* v, size_t n) { juce::Array<juce::var> a; for (size_t i = 0; i < n; ++i) a.add ((double) v[i]); return a; }
template <size_t N> void readFloats (const juce::var& v, std::array<float, N>& out)
{
    if (const auto* a = v.getArray()) for (size_t i = 0; i < N && (int) i < a->size(); ++i) out[i] = (float) (double) (*a)[(int) i];
}
juce::var chainToVar (const HostGraph::PrintChain& c)
{
    auto* o = new juce::DynamicObject(); const juce::var holder (o);
    o->setProperty ("mix", (double) c.mix); o->setProperty ("bypassed", c.bypassed);
    juce::Array<juce::var> inserts;
    for (const auto& i : c.inserts)
    {
        auto* e = new juce::DynamicObject(); const juce::var insert (e);
        e->setProperty ("name", i.name);
        if (auto xml = i.description.createXml()) e->setProperty ("description", xml->toString (juce::XmlElement::TextFormat().singleLine()));
        e->setProperty ("state", i.state.toBase64Encoding());
        e->setProperty ("latency", i.latency); e->setProperty ("bypassed", i.bypassed); e->setProperty ("sandboxed", i.sandboxed);
        e->setProperty ("builtIn", (bool) i.builtIn);
        inserts.add (insert);
    }
    o->setProperty ("inserts", inserts);
    return holder;
}
HostGraph::PrintChain chainFromVar (const juce::var& v)
{
    HostGraph::PrintChain c;
    c.mix = (float) (double) v.getProperty ("mix", 1.0); c.bypassed = v.getProperty ("bypassed", false);
    if (const auto* a = v.getProperty ("inserts", {}).getArray())
        for (const auto& e : *a)
        {
            HostGraph::PrintInsert i;
            i.name = e.getProperty ("name", {}).toString();
            if (auto xml = juce::parseXML (e.getProperty ("description", {}).toString())) i.description.loadFromXml (*xml);
            i.state.fromBase64Encoding (e.getProperty ("state", {}).toString());
            i.latency = e.getProperty ("latency", -1); i.bypassed = e.getProperty ("bypassed", false); i.sandboxed = e.getProperty ("sandboxed", false);
            // A built-in processor is code, not a file: after a reload it cannot be made
            // again, so the stem is re-driven dry and named (createPrintInstance fails).
            if ((bool) e.getProperty ("builtIn", false)) i.sandboxed = true;
            c.inserts.push_back (std::move (i));
        }
    return c;
}
}

bool saveRedrive (const Redrive& r, const juce::File& file)
{
    auto* o = new juce::DynamicObject(); const juce::var holder (o);
    o->setProperty ("version", kRedriveVersion);
    o->setProperty ("rate", r.sampleRate); o->setProperty ("length", (juce::int64) r.length);
    juce::Array<juce::var> drive;
    for (const auto& d : r.drive)
    {
        auto* e = new juce::DynamicObject(); const juce::var record (e);
        e->setProperty ("s", (juce::int64) d.sample); e->setProperty ("t", (juce::int64) d.track);
        int flags = 0;
        for (const bool b : { d.play, d.keepPitch, d.synced, d.loopOn, d.slip, d.original, d.directStems, d.stemPlugins, d.continued }) flags = flags * 2 + (b ? 1 : 0);
        e->setProperty ("f", flags);
        e->setProperty ("tempo", (double) d.tempo); e->setProperty ("pitch", (double) d.pitch); e->setProperty ("rate", (double) d.rate);
        e->setProperty ("pos", d.position); e->setProperty ("seek", d.seek); e->setProperty ("locked", d.locked);
        e->setProperty ("lockedRate", d.lockedRate); e->setProperty ("syncOffset", d.syncOffset);
        e->setProperty ("loopIn", d.loopIn); e->setProperty ("loopOut", d.loopOut);
        e->setProperty ("stemPitch", floats (d.stemPitch.data(), d.stemPitch.size()));
        e->setProperty ("stemGain", floats (d.stemGain.data(), d.stemGain.size()));
        e->setProperty ("stemFilter", floats (d.stemFilter.data(), d.stemFilter.size()));
        e->setProperty ("stemSend", floats (d.stemSend.data(), d.stemSend.size()));
        e->setProperty ("trim", (double) d.trim); e->setProperty ("level", (double) d.level);
        drive.add (record);
    }
    o->setProperty ("drive", drive);
    juce::Array<juce::var> tracks;
    for (const auto& [id, f] : r.tracks)
    {
        auto* e = new juce::DynamicObject(); const juce::var track (e);
        e->setProperty ("id", (juce::int64) id); e->setProperty ("original", f.original.getFullPathName());
        juce::Array<juce::var> stems; for (const auto& s : f.stems) stems.add (s.getFullPathName());
        e->setProperty ("stems", stems); e->setProperty ("separated", f.separated); e->setProperty ("fastTier", f.fastTier);
        tracks.add (track);
    }
    o->setProperty ("tracks", tracks);
    juce::Array<juce::var> chains;
    for (int s = 0; s < kStems; ++s)
    {
        auto* e = new juce::DynamicObject(); const juce::var chain (e);
        e->setProperty ("printed", r.chainPrinted[(size_t) s]);
        e->setProperty ("atStart", chainToVar (r.chains[(size_t) s].atStart));
        juce::Array<juce::var> moves;
        for (const auto& m : r.chains[(size_t) s].moves)
        {
            moves.add ((juce::int64) m.sample); moves.add ((int) m.kind); moves.add (m.insert); moves.add (m.fallbackParameter);
            moves.add (juce::String::toHexString ((juce::int64) m.stableId)); moves.add ((double) m.value);
        }
        e->setProperty ("moves", moves);
        chains.add (chain);
    }
    o->setProperty ("chains", chains);
    return file.replaceWithText (juce::JSON::toString (holder, true));
}

std::shared_ptr<const Redrive> loadRedrive (const juce::File& file)
{
    if (! file.existsAsFile()) return {};
    const auto v = juce::JSON::parse (file);
    if (! v.isObject() || (int) v.getProperty ("version", 0) != kRedriveVersion) return {};
    auto r = std::make_shared<Redrive>();
    r->sampleRate = v.getProperty ("rate", 48000.0);
    r->length = (juce::int64) v.getProperty ("length", 0);
    if (! (r->sampleRate > 0.0) || r->length <= 0) return {};
    if (const auto* a = v.getProperty ("drive", {}).getArray())
        for (const auto& e : *a)
        {
            DriveRecord d;
            d.sample = (juce::int64) e.getProperty ("s", 0); d.track = (std::uint32_t) (juce::int64) e.getProperty ("t", 0);
            int flags = e.getProperty ("f", 0);
            for (bool* b : { &d.continued, &d.stemPlugins, &d.directStems, &d.original, &d.slip, &d.loopOn, &d.synced, &d.keepPitch, &d.play })
            { *b = (flags & 1) != 0; flags >>= 1; }
            d.tempo = (float) (double) e.getProperty ("tempo", 1.0); d.pitch = (float) (double) e.getProperty ("pitch", 1.0);
            d.rate = (float) (double) e.getProperty ("rate", 1.0);
            d.position = e.getProperty ("pos", 0.0); d.seek = e.getProperty ("seek", -1.0); d.locked = e.getProperty ("locked", 0.0);
            d.lockedRate = e.getProperty ("lockedRate", 0.0); d.syncOffset = e.getProperty ("syncOffset", 0.0);
            d.loopIn = e.getProperty ("loopIn", -1.0); d.loopOut = e.getProperty ("loopOut", -1.0);
            readFloats (e.getProperty ("stemPitch", {}), d.stemPitch); readFloats (e.getProperty ("stemGain", {}), d.stemGain);
            readFloats (e.getProperty ("stemFilter", {}), d.stemFilter); readFloats (e.getProperty ("stemSend", {}), d.stemSend);
            d.trim = (float) (double) e.getProperty ("trim", 1.0); d.level = (float) (double) e.getProperty ("level", 1.0);
            r->drive.push_back (d);
        }
    if (const auto* a = v.getProperty ("tracks", {}).getArray())
        for (const auto& e : *a)
        {
            TrackFiles f;
            f.original = juce::File (e.getProperty ("original", {}).toString());
            if (const auto* stems = e.getProperty ("stems", {}).getArray())
                for (int s = 0; s < kStems && s < stems->size(); ++s) f.stems[(size_t) s] = juce::File ((*stems)[s].toString());
            f.separated = e.getProperty ("separated", false); f.fastTier = e.getProperty ("fastTier", false);
            r->tracks[(std::uint32_t) (juce::int64) e.getProperty ("id", 0)] = f;
        }
    if (const auto* a = v.getProperty ("chains", {}).getArray())
        for (int s = 0; s < kStems && s < a->size(); ++s)
        {
            const auto& e = (*a)[s];
            r->chainPrinted[(size_t) s] = e.getProperty ("printed", false);
            r->chains[(size_t) s].atStart = chainFromVar (e.getProperty ("atStart", {}));
            if (const auto* m = e.getProperty ("moves", {}).getArray())
                for (int i = 0; i + 5 < m->size(); i += 6)
                {
                    InsertMove move;
                    move.sample = (juce::int64) (*m)[i]; move.kind = (InsertMove::Kind) (int) (*m)[i + 1];
                    move.insert = (*m)[i + 2]; move.fallbackParameter = (*m)[i + 3];
                    move.stableId = (std::uint64_t) (*m)[i + 4].toString().getHexValue64(); move.value = (float) (double) (*m)[i + 5];
                    r->chains[(size_t) s].moves.push_back (move);
                }
        }
    if (r->drive.empty() || r->tracks.empty()) return {};
    return r;
}
} // namespace stemdeck::stemprint
