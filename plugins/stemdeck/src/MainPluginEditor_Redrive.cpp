// The tempo re-export from intent (2026-12-17): stems and whole channels rendered again
// from their source at the export tempo, and the channel's own recording played where
// none of its stems was edited. Kept apart from the export page so the hooks in
// MainPluginEditor_Workflows.cpp stay two lines.
#include "MainPluginEditor.h"
#include "ArrangementMixdownJob.h"
#include "StemPrint.h"
#include "TempoTimeMap.h"

using stemdeck::offline::MixdownClip;

namespace
{
namespace sp = stemdeck::stemprint;
using Points = std::vector<std::pair<double, float>>;

bool inSpans (const sp::Spans& spans, double t)
{
    for (const auto& [from, to] : spans) if (t >= from && t < to) return true;
    return false;
}

// One stem, or the whole channel, rendered again from the source at the export tempo.
struct StemRedrive final : stemdeck::offline::MixdownRedrive
{
    sp::RenderSpec spec;
    int stem = 0;
    juce::String id;
    juce::String key() const override { return id; }
    bool render (const juce::File& destination, const std::function<bool()>& cancelled,
                 const std::function<void (float)>& progress) override
    { return sp::renderStem (spec, stem, destination, cancelled, progress); }
};

} // namespace

// A row's pitch on one stem of a re-drive: added to the stem's own pitch at every
// instruction, as if its pitch knob had been there all through the take.
void MainPluginEditor::addStemPitch (stemdeck::stemprint::RenderSpec& spec, int stem, int semitones)
{
    if (semitones == 0 || ! juce::isPositiveAndBelow (stem, sp::kStems)) return;
    const auto lane = (size_t) sp::kPlayerLane[(size_t) stem];
    for (auto& d : spec.drive) d.stemPitch[lane] = juce::jlimit (-12.0f, 12.0f, d.stemPitch[lane] + (float) semitones);
}

namespace
{
// Linear between points, held past the ends; 1 when there are none. As the mixdown reads it.
float pointAt (const Points& p, double t)
{
    if (p.empty()) return 1.0f;
    if (t <= p.front().first) return p.front().second;
    if (t >= p.back().first) return p.back().second;
    const auto next = std::lower_bound (p.begin(), p.end(), t, [] (const auto& q, double x) { return q.first < x; });
    const auto& a = *(next - 1); const auto& b = *next;
    return a.second + (b.second - a.second) * (float) ((t - a.first) / juce::jmax (1.0e-9, b.first - a.first));
}

// a(t) x b(t), exact at every point of either and every millisecond of b's ramps.
Points multiplied (const Points& a, const Points& b, double from, double to)
{
    std::vector<double> times { from, to };
    for (const auto& q : a) if (q.first > from && q.first < to) times.push_back (q.first);
    for (size_t i = 0; i < b.size(); ++i)
    {
        if (b[i].first > from && b[i].first < to) times.push_back (b[i].first);
        if (i + 1 < b.size() && b[i].second != b[i + 1].second && b[i + 1].first - b[i].first < 0.2)
            for (double t = b[i].first + 0.001; t < b[i + 1].first; t += 0.001)
                if (t > from && t < to) times.push_back (t);
    }
    std::sort (times.begin(), times.end());
    times.erase (std::unique (times.begin(), times.end(), [] (double x, double y) { return y - x < 1.0e-7; }), times.end());
    Points out;
    for (const double t : times) out.emplace_back (t, pointAt (a, t) * pointAt (b, t));
    return out;
}
} // namespace

MainPluginEditor::RedriveFor MainPluginEditor::makeRedriveFor (double targetBpm)
{
    // A tempo re-export: stems and channels are rendered again from their source at the
    // new tempo (one stretch), as far as the take kept what they were told.
    RedriveFor redriveFor;
    if (targetBpm > 0.0 && tempoRedrive)
    {
        double performedBpm = 0.0; bool assumed = false;
        auto map = std::make_shared<stemdeck::offline::TempoTimeMap> (exportTempoCurve (performedBpm, assumed), targetBpm);
        if (! map->isIdentity())
        {
            auto loaded = std::make_shared<std::map<juce::String, std::shared_ptr<const sp::Redrive>>>();
            auto made = std::make_shared<std::map<juce::String, std::shared_ptr<StemRedrive>>>();
            redriveFor = [this, map, loaded, made] (const sp::ChannelTake& take, int stem, int semitones) -> std::shared_ptr<stemdeck::offline::MixdownRedrive>
            {
                auto source = take.redrive;
                const auto name = take.redriveFile.isNotEmpty() ? take.redriveFile : take.source;
                if (source == nullptr && take.redriveFile.isNotEmpty())
                {
                    if (loaded->count (name) == 0) (*loaded)[name] = sp::loadRedrive (juce::File (take.redriveFile));
                    source = (*loaded)[name];
                }
                if (source == nullptr) return {};
                const auto id = name + "#" + juce::String (stem) + (semitones != 0 ? "@" + juce::String (semitones) : juce::String());
                if (const auto it = made->find (id); it != made->end()) return it->second;
                juce::String why;
                auto spec = processorRef.makeRedriveSpec (*source, stem, *map, why);
                addStemPitch (spec, stem, semitones);        // the row's pitch, in the same one stretch
                std::shared_ptr<StemRedrive> r;
                if (why.isEmpty())
                {
                    r = std::make_shared<StemRedrive>();
                    r->spec = std::move (spec); r->stem = stem; r->id = id;
                }
                else
                {
                    // Never re-drive without an effect that was heard: keep the stretched print.
                    const auto what = stem == sp::kWholeChannel ? "whole channel not re-driven: " + why
                                                                : juce::String (std::array<const char*, 4> { "vocals", "drums", "bass", "other" }[(size_t) juce::jlimit (0, 3, stem)]) + " kept from print: " + why;
                    if (! lastRedriveNotes.contains (what)) lastRedriveNotes << (lastRedriveNotes.isEmpty() ? "" : "; ") << what;
                }
                (*made)[id] = r;
                return r;
            };
        }
    }
    return redriveFor;
}

void MainPluginEditor::addWholeChannels (std::vector<MixdownClip>& clips, const std::vector<PrintedBlockRef>& printed,
                                         const std::function<bool (int)>& laneFilter, double targetBpm, const RedriveFor& redriveFor)
{
    lastWholeChannelSeconds = 0.0;
    // At the performed tempo, the channel's own recording. At another tempo the
    // recording would be stretched a second time, so the channel is re-driven from its
    // source instead; without a re-drive the prints are used.
    bool assumed = false;
    const bool performedTempo = targetBpm <= 0.0 || std::abs (targetBpm - arrangementPerformedBpm (assumed)) < 0.01;
    if (! laneFilter && (performedTempo || redriveFor)) playChannelsWhole (clips, printed, performedTempo ? RedriveFor() : redriveFor);
}

// Where none of a channel's stems was edited, play the channel's own recording instead
// of its four stem prints. Live, the channel's stems were stretched as one signal; the
// prints stretch each stem apart, and the stretcher is not linear, so their sum comes
// out about 0.5 dB quieter where the stems share sound. The recording is the sum as it
// was stretched live, so unedited stretches of the export sound as performed. Edited
// stretches keep the prints; the two meet in a short linear crossfade.
// Not with a lane filter (a stem exported alone), and not where a stem had its own
// filter, send or plug-in on: the clean recording has none of those.
void MainPluginEditor::playChannelsWhole (std::vector<MixdownClip>& clips, const std::vector<PrintedBlockRef>& printed,
                                          const RedriveFor& redriveFor)
{
    constexpr double kCrossfade = 0.020;      // seconds, inside the stretch played whole
    constexpr double kShortest = 0.25;        // shorter unedited stretches stay as prints
    constexpr double kEdgeFade = 0.0035;      // a block's own cut fade (3 ms) is not an edit
    std::map<juce::String, std::vector<const PrintedBlockRef*>> byTake;   // the channel in one take
    for (const auto& p : printed) byTake[p.clip->performed->channel->source].push_back (&p);
    for (const auto& [source, blocks] : byTake)
    {
        const auto& channel = *blocks.front()->clip->performed->channel;
        const juce::File recording (source);
        if (! recording.existsAsFile()) continue;
        // At a new tempo: the channel's stems re-driven together, one stretch.
        std::shared_ptr<stemdeck::offline::MixdownRedrive> wholeRedrive;
        if (redriveFor)
        {
            wholeRedrive = redriveFor (channel, sp::kWholeChannel, 0);
            if (wholeRedrive == nullptr) continue;
        }
        std::array<sp::Spans, sp::kStems> asPlayed, edited;
        const PrintedBlockRef* tone = nullptr;   // an unedited block, for the channel's EQ and filter
        for (const auto* b : blocks)
        {
            const auto& clip = *b->clip;
            const auto& r = *clip.performed;
            const double from = clip.timelineStartSeconds, to = from + clip.lengthSeconds();
            auto& e = edited[(size_t) r.stem];
            const auto* automation = arrangementView.editAutomationForLane (b->lane);
            bool drawn = false;
            if (automation != nullptr) for (const auto& curve : automation->curves) drawn = drawn || ! curve.empty();
            if (std::abs (clip.timelineStartSeconds - clip.trimStartSeconds) > 1.0e-4 || std::abs (clip.gainDb) > 0.01f
                || std::abs (arrangementView.getLaneGainDb (b->lane)) > 0.01f || arrangementView.getLanePitch (b->lane) != 0 || drawn)
            {
                e.emplace_back (from, to);   // moved, louder or quieter: all of it
                continue;
            }
            if (clip.fadeInSeconds > kEdgeFade) e.emplace_back (from, from + clip.fadeInSeconds);
            if (clip.fadeOutSeconds > kEdgeFade) e.emplace_back (to - clip.fadeOutSeconds, to);
            // Run past where it was performed: the performed fade moved to the new end.
            if (clip.trimEndSeconds > r.end + 1.0e-3) e.emplace_back (r.end - r.tail - kCrossfade, to);
            if (clip.trimStartSeconds < r.start - 1.0e-3) e.emplace_back (from, r.start + r.head + kCrossfade);
            asPlayed[(size_t) r.stem].emplace_back (from, to);
            if (tone == nullptr && clip.trimEndSeconds <= r.end + 1.0e-3) tone = b;
        }
        if (tone == nullptr) continue;
        // Elementary pieces between every edge; a piece is whole if every stem is as performed.
        std::vector<double> edges;
        auto addEdges = [&edges] (const sp::Spans& spans) { for (const auto& [a, b] : spans) { edges.push_back (a); edges.push_back (b); } };
        addEdges (channel.plain);
        for (int s = 0; s < sp::kStems; ++s) { addEdges (channel.performed[(size_t) s]); addEdges (asPlayed[(size_t) s]); addEdges (edited[(size_t) s]); }
        std::sort (edges.begin(), edges.end());
        edges.erase (std::unique (edges.begin(), edges.end()), edges.end());
        sp::Spans whole;
        for (size_t i = 0; i + 1 < edges.size(); ++i)
        {
            const double a = juce::jmax (0.0, edges[i]), b = edges[i + 1], m = 0.5 * (a + b);
            if (b <= a) continue;
            bool ok = inSpans (channel.plain, m);
            for (int s = 0; s < sp::kStems && ok; ++s)
            {
                const bool here = inSpans (asPlayed[(size_t) s], m), changed = inSpans (edited[(size_t) s], m);
                ok = ! changed && (here || ! inSpans (channel.performed[(size_t) s], m));
            }
            if (! ok) continue;
            if (! whole.empty() && std::abs (whole.back().second - a) < 1.0e-9) whole.back().second = b;
            else whole.emplace_back (a, b);
        }
        // Nothing to do where no stem plays at all.
        sp::Spans used;
        for (const auto& [a, b] : whole)
        {
            bool sounding = false;
            for (int s = 0; s < sp::kStems; ++s)
                for (const auto& [x, y] : asPlayed[(size_t) s]) sounding = sounding || (x < b && y > a);
            if (sounding && b - a >= kShortest) used.emplace_back (a, b);
        }
        if (used.empty()) continue;
        Points w;   // 1 where the recording plays, 0 where the prints do
        for (const auto& [a, b] : used)
        {
            w.emplace_back (a, 0.0f); w.emplace_back (a + kCrossfade, 1.0f);
            w.emplace_back (b - kCrossfade, 1.0f); w.emplace_back (b, 0.0f);
        }
        Points rest;   // 1 - w
        for (const auto& [t, v] : w) rest.emplace_back (t, 1.0f - v);
        rest.insert (rest.begin(), { -1.0, 1.0f });
        rest.emplace_back (rest.back().first + 1.0, 1.0f);
        for (const auto* b : blocks)
        {
            auto& mix = clips[b->mix];
            const double from = mix.timelineStart, to = from + mix.length;
            bool overlaps = false;
            for (const auto& [x, y] : used) overlaps = overlaps || (x < to && y > from);
            if (overlaps) mix.gainAutomation = multiplied (mix.gainAutomation, rest, from, to);
        }
        // The channel's tone (EQ, filter, echo, reverb) as its unedited block has it.
        auto probe = *tone->clip;
        probe.trimEndSeconds = juce::jmin (probe.trimEndSeconds, probe.performed->end);
        const auto curves = arrangementView.automationForClip (tone->lane, probe);
        for (const auto& [a, b] : used)
        {
            MixdownClip mix;
            mix.file = recording;
            mix.timelineStart = a;
            mix.sourceStart = a;     // the recording is in take time, like the prints
            mix.length = b - a;
            mix.gainAutomation = multiplied (channel.level, w, a, b);
            if (wholeRedrive != nullptr)
            {
                mix.redrive = wholeRedrive;   // written at the prints' headroom
                for (auto& p : mix.gainAutomation) p.second /= sp::kHeadroom;
            }
            mix.lowAutomation = curves.low; mix.midAutomation = curves.mid; mix.highAutomation = curves.high;
            mix.filterAutomation = curves.filter; mix.reverbAutomation = curves.reverb; mix.echoAutomation = curves.echo;
            clips.push_back (std::move (mix));
        }
        lastWholeChannelSeconds += [&used] { double t = 0.0; for (const auto& [a, b] : used) t += b - a; return t; }();
    }
}

// The master tempo as performed, for a tempo re-export: the recorded curve when the
// take has one, so a take whose tempo moved still lands on one target grid.
std::vector<std::pair<double, double>> MainPluginEditor::exportTempoCurve (double& performedBpm, bool& assumed) const
{
    performedBpm = arrangementPerformedBpm (assumed);
    std::vector<std::pair<double, double>> curve;
    if (! assumed)
        for (const auto& p : arrangementView.capturedMasterAutomation().tempoBpm)
            curve.emplace_back (p.first, (double) p.second);
    if (curve.empty()) curve.emplace_back (0.0, performedBpm);
    return curve;
}

