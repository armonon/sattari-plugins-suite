// Stem blocks in the arrangement: turning a take's stem prints into clips, the
// curves a clip plays through, and the edits the Blocks screen offers. All of it
// works on the same clips the full timeline shows, so undo, saving, playback and
// export need nothing special.
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"
#include "GainScale.h"

using namespace sdedit;
namespace sp = stemdeck::stemprint;
namespace blk = stemdeck::blocks;

namespace
{
constexpr double kMinBlockSeconds = 0.05;
constexpr double kEdgeFade = 0.003;             // a cut, without the click

template <typename Points, typename Map>
sp::Curve converted (const Points& points, Map map)
{
    sp::Curve out; out.reserve (points.size());
    for (const auto& [t, v] : points) out.emplace_back (t, map (v));
    return out;
}

sp::Curve product (const sp::Curve& a, const sp::Curve& b)
{
    if (a.empty()) return b;
    if (b.empty()) return a;
    std::vector<double> times;
    for (const auto& p : a) times.push_back (p.first);
    for (const auto& p : b) times.push_back (p.first);
    std::sort (times.begin(), times.end());
    times.erase (std::unique (times.begin(), times.end()), times.end());
    sp::Curve out;
    for (const double t : times) out.emplace_back (t, sp::levelAt (a, t) * sp::levelAt (b, t));
    return out;
}
}

MainPluginEditor::ArrangementRecorderView::ClipAutomation MainPluginEditor::ArrangementRecorderView::automationForClip (int lane, const LaneClip& clip) const
{
    ClipAutomation out;
    if (! juce::isPositiveAndBelow (lane, numLanes)) return out;

    const bool stem = clip.performed != nullptr;
    const int source = stem && clip.sourceChannel >= 0 ? clip.sourceChannel : lane;
    const auto& dsp = capturedDsp[(size_t) source];
    out.low = dsp.lowDb; out.mid = dsp.midDb; out.high = dsp.highDb;
    out.filter = dsp.filter; out.reverb = dsp.reverbMix; out.echo = dsp.echoMix;
    if (stem)
    {
        const auto& r = *clip.performed;
        const double shift = clip.timelineStartSeconds - clip.trimStartSeconds;
        for (auto* curve : { &out.low, &out.mid, &out.high, &out.filter, &out.reverb, &out.echo })
        {
            // A bass cut or filter sweep made in a handover moves with it.
            for (const auto& s : clip.toneShifts)
                *curve = s.after ? blk::slideAfter (*curve, s.at, s.by) : blk::slideBefore (*curve, s.at, s.by);
            // A block pulled past where it was performed keeps the tone it had there.
            // What happened to the channel afterwards (a bass cut for the next track)
            // was about the mix it has now outgrown.
            if (clip.trimEndSeconds > r.end + 1.0e-3 && ! curve->empty())
            {
                const double hold = r.end - r.tail;
                const float value = sp::levelAt (*curve, hold);
                while (! curve->empty() && curve->back().first >= hold) curve->pop_back();
                curve->emplace_back (hold, value);
            }
            for (auto& p : *curve) p.first += shift;
        }
        out.gain = sp::levelForTrim (r, clip.trimStartSeconds, clip.trimEndSeconds);
        for (auto& p : out.gain) { p.first += shift; p.second /= sp::kHeadroom; }
    }

    const auto& curves = editAuto[(size_t) lane].curves;
    const auto eqDb = [] (float v) { return stemdeck::gainscale::normToBipolarDb (v, -24.0f, 24.0f); };
    const auto bipolar = [] (float v) { return juce::jmap (v, -1.0f, 1.0f); };
    const auto unit = [] (float v) { return juce::jlimit (0.0f, 1.0f, v); };
    if (! curves[volumeAuto].empty())
        out.gain = product (out.gain, converted (curves[volumeAuto], stemdeck::gainscale::controlNormToLinear));
    if (! curves[lowAuto].empty())    out.low    = converted (curves[lowAuto], eqDb);
    if (! curves[midAuto].empty())    out.mid    = converted (curves[midAuto], eqDb);
    if (! curves[highAuto].empty())   out.high   = converted (curves[highAuto], eqDb);
    if (! curves[filterAuto].empty()) out.filter = converted (curves[filterAuto], bipolar);
    if (! curves[reverbAuto].empty()) out.reverb = converted (curves[reverbAuto], unit);
    if (! curves[echoAuto].empty())   out.echo   = converted (curves[echoAuto], unit);
    return out;
}

bool MainPluginEditor::ArrangementRecorderView::hasStemBlocks() const noexcept
{
    for (const auto& lane : clips)
        for (const auto& clip : lane) if (clip.performed != nullptr && clip.active) return true;
    return false;
}

bool MainPluginEditor::ArrangementRecorderView::applyStemPrints (const std::vector<sp::Channel>& channels)
{
    int first = -1;
    for (int lane = numPerformanceLanes; lane + sp::kStems <= numLanes && first < 0; ++lane)
    {
        bool free = true;
        for (int i = lane; i < lane + sp::kStems; ++i)
            free = free && clips[(size_t) i].empty() && midiClips[(size_t) i].empty();
        if (free) first = lane;
    }
    if (first < 0 || channels.empty() || formatManager == nullptr) return false;
    for (const auto& c : channels)
        for (const auto& f : c.files) if (! f.existsAsFile()) return false;

    auto before = captureFullState();
    for (int s = 0; s < sp::kStems; ++s)
    {
        const int lane = first + s;
        auto& track = trackStates[(size_t) lane];
        track = {};
        track.type = TrackType::StemLayer;
        track.name = stemdeck::blocks::stemName (s);
        track.inputRoute = "Stem source";
        laneDisplayNames[(size_t) lane] = track.name;
        editAuto[(size_t) lane] = {};
        laneMuted[(size_t) lane] = laneSoloed[(size_t) lane] = false;
        laneGainDb[(size_t) lane] = 0.0f;
        lanePitch[(size_t) lane] = 0;
    }
    for (const auto& c : channels)
    {
        for (auto& clip : clips[(size_t) c.slot]) clip.active = false;
        std::array<double, sp::kStems> durations {};
        for (int s = 0; s < sp::kStems; ++s)
            if (std::unique_ptr<juce::AudioFormatReader> reader { formatManager->createReaderFor (c.files[(size_t) s]) })
                durations[(size_t) s] = (double) reader->lengthInSamples / juce::jmax (1.0, reader->sampleRate);
        for (const auto& region : c.regions)
        {
            const double duration = durations[(size_t) region.stem];
            const double end = juce::jmin (region.end, duration);
            if (end - region.start < kMinBlockSeconds) continue;
            // An edge whose performed curve already reaches silence is the live 30 ms
            // glide, so it gets no extra fade; any other edge is a hard cut (take start
            // or end, a track change, a stop, a jump) and keeps kEdgeFade. 0.001 is
            // StemPrint's kSilent (-60 dB). Blocks printed before the glide fix do not
            // end in silence and keep the 3 ms fade.
            const bool silentIn  = region.head > 0.0 && ! region.curve.empty() && region.curve.front().second <= 0.001f;
            const bool silentOut = region.tail > 0.0 && ! region.curve.empty() && region.curve.back().second  <= 0.001f;
            LaneClip clip { c.files[(size_t) region.stem], duration, region.start, end, region.start,
                            silentIn ? 0.0 : kEdgeFade, silentOut ? 0.0 : kEdgeFade, false, region.label };
            clip.performed = std::make_shared<const sp::Region> (region);
            clip.sourceChannel = c.slot;
            ensureClipThumb (clip.file);
            clips[(size_t) (first + region.stem)].push_back (std::move (clip));
        }
    }
    for (int s = 0; s < sp::kStems; ++s)
        std::sort (clips[(size_t) (first + s)].begin(), clips[(size_t) (first + s)].end(),
                   [] (const auto& a, const auto& b) { return a.timelineStartSeconds < b.timelineStartSeconds; });
    visibleLanes = juce::jmax (visibleLanes, first + sp::kStems);
    selectedLane = selectedClip = -1;
    mode = Mode::Finished;
    commitEdit (std::move (before), "Split into stems");
    if (onLaneMixChanged) onLaneMixChanged();
    repaint();
    return true;
}

double MainPluginEditor::ArrangementRecorderView::contentSeconds() const
{
    double end = 0.0;
    for (int lane = 0; lane < numLanes; ++lane)
        for (const auto& clip : clips[(size_t) lane]) if (clip.active) end = juce::jmax (end, clip.timelineEndSeconds());
    for (const auto& clip : clips[(size_t) masterLane]) end = juce::jmax (end, clip.timelineEndSeconds());
    return end;
}

float MainPluginEditor::ArrangementRecorderView::laneVolumeAt (int lane, double seconds) const
{
    if (! juce::isPositiveAndBelow (lane, numLanes)) return 1.0f;
    const auto& points = editAuto[(size_t) lane].pointsForTarget (volumeAuto);
    if (points.empty()) return 1.0f;
    const auto next = std::lower_bound (points.begin(), points.end(), seconds, [] (const auto& p, double t) { return p.first < t; });
    if (next == points.begin()) return stemdeck::gainscale::controlNormToLinear (points.front().second);
    if (next == points.end())   return stemdeck::gainscale::controlNormToLinear (points.back().second);
    const auto& a = *(next - 1);
    const double along = (seconds - a.first) / juce::jmax (1.0e-9, next->first - a.first);
    return stemdeck::gainscale::controlNormToLinear ((float) juce::jmap (along, (double) a.second, (double) next->second));
}

bool MainPluginEditor::ArrangementRecorderView::clipIsTurnedDown (int lane, int index) const
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes) || ! juce::isPositiveAndBelow (index, (int) clips[(size_t) lane].size())) return false;
    const auto& clip = clips[(size_t) lane][(size_t) index];
    const auto& points = editAuto[(size_t) lane].pointsForTarget (volumeAuto);
    if (clip.performed != nullptr || points.empty()) return false;
    const double from = clip.timelineStartSeconds, to = clip.timelineEndSeconds();
    if (laneVolumeAt (lane, from) > 1.0e-4f || laneVolumeAt (lane, to) > 1.0e-4f) return false;
    return std::none_of (points.begin(), points.end(), [&] (const auto& p)
        { return p.first > from && p.first < to && stemdeck::gainscale::controlNormToLinear (p.second) > 1.0e-4f; });
}

std::vector<float> MainPluginEditor::ArrangementRecorderView::clipPeaks (int lane, int index, int count) const
{
    std::vector<float> peaks ((size_t) juce::jmax (0, count), 0.0f);
    if (! juce::isPositiveAndBelow (lane, numEditableLanes) || ! juce::isPositiveAndBelow (index, (int) clips[(size_t) lane].size())) return peaks;
    const auto& clip = clips[(size_t) lane][(size_t) index];
    const auto* thumb = thumbForClip (lane, clip);
    if (thumb == nullptr || thumb->getNumChannels() == 0) return peaks;
    const auto level = clip.performed != nullptr ? sp::levelForTrim (*clip.performed, clip.trimStartSeconds, clip.trimEndSeconds) : sp::Curve();
    const float scale = juce::Decibels::decibelsToGain (clip.gainDb) / (clip.performed != nullptr ? sp::kHeadroom : 1.0f);
    const double step = clip.lengthSeconds() / juce::jmax (1, count);
    for (int i = 0; i < count; ++i)
    {
        const double from = clip.trimStartSeconds + step * i, middle = from + step * 0.5;
        float peak = 0.0f;
        for (int c = 0; c < thumb->getNumChannels(); ++c)
        {
            float low = 0.0f, high = 0.0f;
            thumb->getApproximateMinMax (from, from + step, c, low, high);
            peak = juce::jmax (peak, std::abs (low), std::abs (high));
        }
        peak *= sp::levelAt (level, middle) * scale;
        // A whole channel is recorded before its fader: draw it at the level it plays.
        if (clip.performed == nullptr) peak *= laneVolumeAt (lane, clip.timelineStartSeconds + middle - clip.trimStartSeconds);
        if (clip.fadeInSeconds > 0.0)  peak *= (float) juce::jlimit (0.0, 1.0, (middle - clip.trimStartSeconds) / clip.fadeInSeconds);
        if (clip.fadeOutSeconds > 0.0) peak *= (float) juce::jlimit (0.0, 1.0, (clip.trimEndSeconds - middle) / clip.fadeOutSeconds);
        peaks[(size_t) i] = juce::jlimit (0.0f, 1.0f, peak);
    }
    return peaks;
}

bool MainPluginEditor::ArrangementRecorderView::isSilent (int lane) const
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes) || clips[(size_t) lane].empty()) return false;
    for (const auto& clip : clips[(size_t) lane])
    {
        // The thumbnail settles most lanes at once, but it is 8-bit: it cannot tell a
        // quiet mic from no mic, and a quiet mic must not vanish from the screen.
        const auto* thumb = thumbForClip (lane, clip);
        if (thumb == nullptr || thumb->getApproximatePeak() > 0.02f) return false;
        auto& known = silence[clip.file.getFullPathName()];
        if (known == nullptr)
        {
            known = std::make_shared<std::atomic<int>> (-1);
            if (silencePool == nullptr) silencePool = std::make_unique<juce::ThreadPool> (1);
            struct Job : juce::ThreadPoolJob
            {
                Job (juce::File f, std::shared_ptr<std::atomic<int>> r) : ThreadPoolJob ("silence"), file (std::move (f)), result (std::move (r)) {}
                JobStatus runJob() override
                {
                    juce::AudioFormatManager formats; formats.registerBasicFormats();
                    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
                    if (reader == nullptr) { result->store (0); return jobHasFinished; }
                    const int channels = (int) juce::jmin (2u, reader->numChannels);
                    juce::AudioBuffer<float> block (channels, 1 << 16);
                    for (juce::int64 at = 0; at < reader->lengthInSamples; at += block.getNumSamples())
                    {
                        if (shouldExit()) return jobHasFinished;
                        const int n = (int) juce::jmin ((juce::int64) block.getNumSamples(), reader->lengthInSamples - at);
                        if (! reader->read (&block, 0, n, at, true, true) || block.getMagnitude (0, n) > 1.0e-4f) { result->store (0); return jobHasFinished; }
                    }
                    result->store (1);
                    return jobHasFinished;
                }
                juce::File file; std::shared_ptr<std::atomic<int>> result;
            };
            silencePool->addJob (new Job (clip.file, known), true);
        }
        if (known->load() != 1) return false;
    }
    return true;
}

juce::Range<double> MainPluginEditor::ArrangementRecorderView::edgeLimits (int lane, int index, bool endEdge) const
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes) || ! juce::isPositiveAndBelow (index, (int) clips[(size_t) lane].size())) return {};
    const auto& clip = clips[(size_t) lane][(size_t) index];
    const double shift = clip.timelineStartSeconds - clip.trimStartSeconds;
    if (endEdge)
        return { clip.timelineStartSeconds + kMinBlockSeconds,
                 shift + (clip.performed != nullptr ? juce::jmin (clip.durationSeconds, clip.performed->until) : clip.durationSeconds) };
    return { juce::jmax (0.0, shift + (clip.performed != nullptr ? clip.performed->from : 0.0)),
             clip.timelineEndSeconds() - kMinBlockSeconds };
}

int MainPluginEditor::ArrangementRecorderView::handoverPartner (int lane, int index) const
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes) || ! juce::isPositiveAndBelow (index, (int) clips[(size_t) lane].size())) return -1;
    const auto& laneClips = clips[(size_t) lane];
    const auto& a = laneClips[(size_t) index];
    int best = -1;
    for (int i = 0; i < (int) laneClips.size(); ++i)
    {
        const auto& b = laneClips[(size_t) i];
        if (i == index || ! b.active || b.timelineStartSeconds <= a.timelineStartSeconds
            || b.timelineEndSeconds() <= a.timelineEndSeconds()) continue;
        if (best < 0 || b.timelineStartSeconds < laneClips[(size_t) best].timelineStartSeconds) best = i;
    }
    if (best < 0) return -1;
    const auto& b = laneClips[(size_t) best];
    const double fades = juce::jmax (a.fadeOutSeconds, b.fadeInSeconds,
                                     a.performed != nullptr ? a.performed->tail : 0.0,
                                     b.performed != nullptr ? b.performed->head : 0.0);
    const double gap = b.timelineStartSeconds - a.timelineEndSeconds();
    return gap <= 2.0 && gap >= -(fades + 4.0) ? best : -1;
}

double MainPluginEditor::ArrangementRecorderView::moveEdge (int lane, int index, bool endEdge, double delta, bool together)
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes) || ! juce::isPositiveAndBelow (index, (int) clips[(size_t) lane].size())) return 0.0;
    auto& clip = clips[(size_t) lane][(size_t) index];
    if (clip.locked) return 0.0;
    const int partner = endEdge && together ? handoverPartner (lane, index) : -1;
    const auto limits = edgeLimits (lane, index, endEdge);
    const double edge = endEdge ? clip.timelineEndSeconds() : clip.timelineStartSeconds;
    delta = juce::jlimit (juce::jmin (0.0, limits.getStart() - edge), juce::jmax (0.0, limits.getEnd() - edge), delta);
    if (partner >= 0 && ! clips[(size_t) lane][(size_t) partner].locked)
    {
        auto& next = clips[(size_t) lane][(size_t) partner];
        const auto nextLimits = edgeLimits (lane, partner, false);
        delta = juce::jlimit (juce::jmin (0.0, nextLimits.getStart() - next.timelineStartSeconds),
                              juce::jmax (0.0, nextLimits.getEnd() - next.timelineStartSeconds), delta);
        next.timelineStartSeconds += delta;
        next.trimStartSeconds += delta;
    }
    if (endEdge) clip.trimEndSeconds += delta;
    else { clip.trimStartSeconds += delta; clip.timelineStartSeconds += delta; }
    clip.fadeInSeconds = juce::jmin (clip.fadeInSeconds, clip.lengthSeconds());
    clip.fadeOutSeconds = juce::jmin (clip.fadeOutSeconds, clip.lengthSeconds() - clip.fadeInSeconds);
    repaint();
    return delta;
}

// ── Handovers ───────────────────────────────────────────────────────────────
std::vector<MainPluginEditor::ArrangementRecorderView::SongPass> MainPluginEditor::ArrangementRecorderView::songPasses() const
{
    std::vector<SongPass> out;
    for (int lane = 0; lane < numLanes; ++lane)
        for (int i = 0; i < (int) clips[(size_t) lane].size(); ++i)
        {
            const auto& c = clips[(size_t) lane][(size_t) i];
            if (! c.active || c.performed == nullptr) continue;
            const double shift = c.timelineStartSeconds - c.trimStartSeconds;
            auto at = std::find_if (out.begin(), out.end(), [&] (const SongPass& p)
            {
                // A jump inside the song starts a new stretch of it, still the same play.
                return p.channel == c.sourceChannel && p.title == c.label && std::abs (p.shift - shift) < 0.02
                    && (std::abs (p.from - c.performed->from) < 0.5
                        || (c.timelineStartSeconds <= p.end + 2.0 && c.timelineEndSeconds() >= p.start - 2.0));
            });
            if (at == out.end())
            {
                out.push_back ({ c.sourceChannel, c.label, c.timelineStartSeconds, c.timelineEndSeconds(), c.performed->from, c.performed->until, shift, {} });
                at = out.end() - 1;
            }
            at->start = juce::jmin (at->start, c.timelineStartSeconds);
            at->end = juce::jmax (at->end, c.timelineEndSeconds());
            at->from = juce::jmin (at->from, c.performed->from);
            at->until = juce::jmax (at->until, c.performed->until);
            at->clips.emplace_back (lane, i);
        }
    std::stable_sort (out.begin(), out.end(), [] (const auto& a, const auto& b) { return a.start < b.start; });
    return out;
}

std::vector<MainPluginEditor::ArrangementRecorderView::Handover> MainPluginEditor::ArrangementRecorderView::handovers() const
{
    // A stem cut or brought in this close to the overlap belongs to the same move.
    constexpr double kNear = 4.0;
    std::vector<Handover> out;
    const auto passes = songPasses();
    for (size_t a = 0; a < passes.size(); ++a)
        for (size_t b = 0; b < passes.size(); ++b)
        {
            const auto& p = passes[a]; const auto& q = passes[b];
            if (a == b || q.start <= p.start + 0.05 || q.end <= p.end + 0.05 || q.start > p.end + 2.0) continue;
            // One channel cannot play its song twice at once: a pass of the same song on the
            // same channel that overlaps this one is a stem slid along (moved a few bars), not
            // a new play. Pairing them read "B to B" on the handover bar (2026-12-19).
            if (p.channel == q.channel && p.title == q.title && q.start < p.end - 0.05) continue;
            Handover h;
            h.from = p.channel; h.to = q.channel;
            const double from = juce::jmin (q.start, p.end), to = juce::jmax (q.start, p.end);
            h.start = from; h.end = to;
            const auto add = [&] (const SongPass& pass, bool outgoing)
            {
                for (const auto& [lane, index] : pass.clips)
                {
                    const auto& c = clips[(size_t) lane][(size_t) index];
                    Handover::Edge e { lane, index, false, false, outgoing };
                    const double s = c.timelineStartSeconds, t = c.timelineEndSeconds();
                    if (outgoing) { e.end = t >= from - kNear; e.start = e.end && s >= from - kNear && s > p.start + 0.05; }
                    else          { e.start = s <= to + kNear; e.end = e.start && t <= to + 0.05; }
                    if (! e.start && ! e.end) continue;
                    if (e.start) { h.start = juce::jmin (h.start, s); h.end = juce::jmax (h.end, s); }
                    if (e.end)   { h.start = juce::jmin (h.start, t); h.end = juce::jmax (h.end, t); }
                    h.edges.push_back (e);
                }
            };
            add (p, true); add (q, false);
            out.push_back (std::move (h));
            break;      // to the next song in; a third one is the second one's handover
        }
    std::stable_sort (out.begin(), out.end(), [] (const auto& a, const auto& b) { return a.start < b.start; });
    return out;
}

MainPluginEditor::ArrangementRecorderView::HandoverLimits MainPluginEditor::ArrangementRecorderView::handoverLimits (const Handover& h, bool slide) const
{
    HandoverLimits out { -1.0e9, 1.0e9, {}, {} };
    const auto letter = [] (int channel) { return juce::String::charToString ((juce::juce_wchar) ('A' + juce::jlimit (0, 25, channel))); };
    const auto early = [&] (double d, const juce::String& why) { if (d > out.earliest) { out.earliest = d; out.early = why; } };
    const auto late  = [&] (double d, const juce::String& why) { if (d < out.latest)   { out.latest = d;   out.late = why; } };
    if (slide && takeTempoVaried) return { 0.0, 0.0, "The tempo moves during this take, so songs cannot slide against it.",
                                                      "The tempo moves during this take, so songs cannot slide against it." };
    const juce::String fits = "A block would disappear.";
    for (const auto& e : h.edges)
    {
        const auto& c = clips[(size_t) e.lane][(size_t) e.clip];
        if (c.locked) return { 0.0, 0.0, "A block in it is locked.", "A block in it is locked." };
        if (slide && ! e.outgoing) { early (-c.timelineStartSeconds, "That is the start of the mix."); continue; }
        const double from = c.performed != nullptr ? juce::jmax (0.0, c.performed->from) : 0.0;
        const double until = c.performed != nullptr ? juce::jmin (c.durationSeconds, c.performed->until) : c.durationSeconds;
        // The fade on the side that stays needs its room.
        const double fades = c.performed != nullptr ? c.performed->head + c.performed->tail : c.fadeInSeconds + c.fadeOutSeconds;
        const double spare = juce::jmax (0.0, c.lengthSeconds() - fades - kMinBlockSeconds);
        if (e.end)   late  (juce::jmax (0.0, until - c.trimEndSeconds), "There is no more of " + letter (c.sourceChannel) + " after this.");
        if (e.start) early (juce::jmin (0.0, from - c.trimStartSeconds), letter (c.sourceChannel) + " had not started before this. Hold Shift to bring its song along.");
        if (e.end && ! e.start) early (-spare, fits);
        if (e.start && ! e.end) late (spare, fits);
        // A block moved whole must not run over its neighbours from the same song.
        if (e.start && e.end)
            for (int i = 0; i < (int) clips[(size_t) e.lane].size(); ++i)
            {
                const auto& n = clips[(size_t) e.lane][(size_t) i];
                if (i == e.clip || ! n.active || n.sourceChannel != c.sourceChannel || n.performed == nullptr) continue;
                const bool moves = std::any_of (h.edges.begin(), h.edges.end(), [&] (const auto& o) { return o.lane == e.lane && o.clip == i; });
                if (moves) continue;
                if (n.timelineEndSeconds() <= c.timelineStartSeconds) early (juce::jmin (0.0, n.timelineEndSeconds() - c.timelineStartSeconds), fits);
                else if (n.timelineStartSeconds >= c.timelineEndSeconds()) late (juce::jmax (0.0, n.timelineStartSeconds - c.timelineEndSeconds()), fits);
            }
    }
    return out;
}

void MainPluginEditor::ArrangementRecorderView::moveHandover (const Handover& h, double by, bool slide)
{
    if (std::abs (by) < 1.0e-9) return;
    std::array<std::vector<bool>, numLanes> touched;
    for (int lane = 0; lane < numLanes; ++lane) touched[(size_t) lane].assign (clips[(size_t) lane].size(), false);
    for (const auto& e : h.edges)
    {
        auto& c = clips[(size_t) e.lane][(size_t) e.clip];
        if (slide && ! e.outgoing) continue;                     // it slides whole, below
        touched[(size_t) e.lane][(size_t) e.clip] = true;
        const double shift = c.timelineStartSeconds - c.trimStartSeconds;
        if (c.performed != nullptr)
        {
            auto r = *c.performed;
            // Where the moving part begins (outgoing) or stops (incoming), in take time.
            const double at = e.outgoing ? juce::jmin (h.start - shift, r.end - r.tail) : juce::jmax (h.end - shift, r.start + r.head);
            if (e.start && e.end) for (auto& p : r.curve) p.first += by;
            else r.curve = e.outgoing ? blk::slideAfter (r.curve, at, by) : blk::slideBefore (r.curve, at, by);
            if (e.start) r.start += by;
            if (e.end)   r.end += by;
            c.performed = std::make_shared<const sp::Region> (std::move (r));
            c.toneShifts.push_back ({ at, by, e.outgoing, e.end });
        }
        if (e.start) { c.trimStartSeconds += by; c.timelineStartSeconds += by; }
        if (e.end)   c.trimEndSeconds += by;
    }
    if (slide)
    {
        for (int lane = 0; lane < numLanes; ++lane)
        {
            bool whole = false;
            for (int i = 0; i < (int) clips[(size_t) lane].size(); ++i)
            {
                auto& c = clips[(size_t) lane][(size_t) i];
                if (touched[(size_t) lane][(size_t) i] || c.timelineStartSeconds < h.start - 1.0e-6) continue;
                c.timelineStartSeconds = juce::jmax (0.0, c.timelineStartSeconds + by);
                whole = whole || c.performed == nullptr;
            }
            for (auto& m : midiClips[(size_t) lane])
                if (m.timelineStartSeconds >= h.start - 1.0e-6) m.timelineStartSeconds = juce::jmax (0.0, m.timelineStartSeconds + by);
            for (auto& curve : editAuto[(size_t) lane].curves) curve = blk::slideAfter (curve, h.start, by);
            // A stem block carries its channel's tone with it. A whole recording reads it
            // off the timeline.
            if (whole && std::none_of (clips[(size_t) lane].begin(), clips[(size_t) lane].end(), [] (const auto& c) { return c.performed != nullptr; }))
                if (std::any_of (clips[(size_t) lane].begin(), clips[(size_t) lane].end(), [] (const auto& c) { return c.active; }))
                {
                    auto& d = capturedDsp[(size_t) lane];
                    for (auto* curve : { &d.lowDb, &d.midDb, &d.highDb, &d.filter, &d.reverbMix, &d.echoMix }) *curve = blk::slideAfter (*curve, h.start, by);
                }
        }
        for (auto* curve : { &capturedMaster.gainDb, &capturedMaster.fxX, &capturedMaster.fxY, &capturedMaster.smartAmount,
                             &capturedMaster.smartMode, &capturedMaster.smartOn, &capturedMaster.limiterCeilingDb })
            *curve = blk::slideAfter (*curve, h.start, by);
    }
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::runInBackground (std::unique_ptr<juce::ThreadPoolJob> job) const
{
    if (silencePool == nullptr) silencePool = std::make_unique<juce::ThreadPool> (1);
    silencePool->addJob (job.release(), true);
}

juce::String MainPluginEditor::ArrangementRecorderView::barGridKey (double fallbackBpm) const
{
    juce::String key;                                    // the take and its clock, then how far the grid reaches
    const auto add = [&key] (const std::vector<std::pair<double, float>>& c)
    { key << (int) c.size(); if (! c.empty()) key << ":" << c.front().first << ":" << c.front().second << ":" << c.back().first << ":" << c.back().second; key << ","; };
    add (capturedMaster.clockBeat); add (capturedMaster.clockBpm); add (capturedMaster.tempoBpm);
    double first = -1.0;
    for (const auto& lane : clips) for (const auto& c : lane) if (c.performed != nullptr && (first < 0.0 || c.performed->from < first)) first = c.performed->from;
    key << first << "," << takePerformedBpm << "," << fallbackBpm << "," << getTakeMaster().getFileName();
    return key + "|" + juce::String ((int) (contentSeconds() / 120.0));
}

stemdeck::blocks::BarGrid MainPluginEditor::ArrangementRecorderView::barGrid (double fallbackBpm) const
{
    const double end = std::floor (contentSeconds() / 120.0) * 120.0 + 420.0;
    const auto& beat = capturedMaster.clockBeat; const auto& bpm = capturedMaster.clockBpm;
    if (! beat.empty() && beat.size() == bpm.size())
    {
        std::vector<blk::BarGrid::Anchor> anchors;
        for (size_t i = 0; i < beat.size(); ++i) anchors.push_back ({ beat[i].first, (double) beat[i].second, (double) bpm[i].second });
        return blk::BarGrid::fromClock (std::move (anchors), end);
    }
    // Before the clock was logged. The beat stands still until something plays, so a take
    // started on a silent board counts from its first song.
    double first = -1.0;
    for (const auto& lane : clips)
        for (const auto& c : lane)
            if (c.performed != nullptr && (first < 0.0 || c.performed->from < first)) first = c.performed->from;
    return blk::BarGrid::fromTempo (capturedMaster.tempoBpm, juce::jmax (0.0, first), takePerformedBpm > 0.0 ? takePerformedBpm : fallbackBpm, end);
}

double MainPluginEditor::ArrangementRecorderView::endFadeSeconds (int lane, int index) const
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes) || ! juce::isPositiveAndBelow (index, (int) clips[(size_t) lane].size())) return 0.0;
    const auto& clip = clips[(size_t) lane][(size_t) index];
    return juce::jmax (clip.fadeOutSeconds, clip.performed != nullptr ? clip.performed->tail : 0.0);
}

void MainPluginEditor::ArrangementRecorderView::setEndFade (int lane, int index, double seconds)
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes) || ! juce::isPositiveAndBelow (index, (int) clips[(size_t) lane].size())) return;
    auto& clip = clips[(size_t) lane][(size_t) index];
    if (clip.performed != nullptr && clip.performed->tail > 0.0)
    {
        // Drop the performed fade: hold the level it was falling from.
        auto flat = sp::sliced (*clip.performed, clip.trimStartSeconds, clip.trimEndSeconds, clip.trimStartSeconds, clip.trimEndSeconds);
        const double body = flat.end - flat.tail;
        const float held = sp::levelAt (flat.curve, body);
        while (! flat.curve.empty() && flat.curve.back().first >= body) flat.curve.pop_back();
        flat.curve.emplace_back (body, held);
        flat.tail = 0.0;
        clip.performed = std::make_shared<const sp::Region> (std::move (flat));
    }
    clip.fadeOutSeconds = juce::jlimit (clip.performed != nullptr ? kEdgeFade : 0.0,
                                        juce::jmax (kEdgeFade, clip.lengthSeconds() - clip.fadeInSeconds), seconds);
    repaint();
}

bool MainPluginEditor::ArrangementRecorderView::handOverAt (int lane, int index, double t)
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes) || ! juce::isPositiveAndBelow (index, (int) clips[(size_t) lane].size())) return false;
    auto& laneClips = clips[(size_t) lane];
    int next = -1;
    for (int i = 0; i < (int) laneClips.size(); ++i)
        if (i != index && laneClips[(size_t) i].active && laneClips[(size_t) i].timelineStartSeconds > laneClips[(size_t) index].timelineStartSeconds
            && (next < 0 || laneClips[(size_t) i].timelineStartSeconds < laneClips[(size_t) next].timelineStartSeconds)) next = i;
    if (next < 0 || laneClips[(size_t) index].locked || laneClips[(size_t) next].locked) return false;
    if (! edgeLimits (lane, index, true).contains (t) || ! edgeLimits (lane, next, false).contains (t)) return false;
    setEndFade (lane, index, 0.0);
    moveEdge (lane, index, true, t - laneClips[(size_t) index].timelineEndSeconds(), false);
    moveEdge (lane, next, false, t - laneClips[(size_t) next].timelineStartSeconds, false);
    auto& b = laneClips[(size_t) next];
    b.fadeInSeconds = b.performed != nullptr ? kEdgeFade : 0.0;
    if (b.performed != nullptr && b.performed->head > 0.0)
    {
        auto flat = sp::sliced (*b.performed, b.trimStartSeconds, b.trimEndSeconds, b.trimStartSeconds, b.trimEndSeconds);
        const double body = flat.start + flat.head;
        const float held = sp::levelAt (flat.curve, body);
        sp::Curve kept { { flat.start, held } };
        for (const auto& p : flat.curve) if (p.first > body) kept.push_back (p);
        flat.curve = std::move (kept);
        flat.head = 0.0;
        b.performed = std::make_shared<const sp::Region> (std::move (flat));
    }
    return true;
}
