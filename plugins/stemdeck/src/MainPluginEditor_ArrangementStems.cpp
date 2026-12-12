// Stem blocks in the arrangement: turning a take's stem prints into clips, the
// curves a clip plays through, and the edits the Blocks screen offers. All of it
// works on the same clips the full timeline shows, so undo, saving, playback and
// export need nothing special.
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"
#include "GainScale.h"

using namespace sdedit;
namespace sp = stemdeck::stemprint;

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
            LaneClip clip { c.files[(size_t) region.stem], duration, region.start, end, region.start,
                            kEdgeFade, kEdgeFade, false, region.label };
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
    commitEdit (std::move (before));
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
