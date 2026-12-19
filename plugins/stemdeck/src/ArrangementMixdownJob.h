#pragma once

// Shared block-based offline renderer used by desktop and mobile arrangements.
// Source media stays untouched. Each reader uses bounded scratch storage; no
// complete song is decoded into RAM. Jobs must run on a drained worker pool.
#include <JuceHeader.h>
#include "Interpolation.h"
#include "EQProcessor.h"
#include "FilterProcessor.h"
#include "DeckFX.h"
#include "MasterFx.h"
#include "SmartMaster.h"
#include "MidiClipPlayer.h"
#include "OfflineStretch.h"
#include "TempoTimeMap.h"
#include <map>
#include <memory>
#include "MasterLimiter.h"
#include "LoudnessMeter.h"
#include <algorithm>
#include <atomic>
#include <limits>

namespace stemdeck::offline
{
// A clip that can be rendered again from its source at the export tempo, instead of
// stretching its file (StemPrint's re-drive). The render is in exported time: what
// sat at performed time t in the clip's file sits at map(t) in the render.
struct MixdownRedrive
{
    virtual ~MixdownRedrive() = default;
    virtual juce::String key() const = 0;   // clips with the same key share one render
    // Worker thread. False on cancel or failure.
    virtual bool render (const juce::File& destination, const std::function<bool()>& cancelled,
                         const std::function<void (float)>& progress) = 0;
};

struct MixdownClip
{
    juce::File file;
    double timelineStart = 0.0;
    double sourceStart = 0.0;
    double length = 0.0;
    double fadeIn = 0.0;
    double fadeOut = 0.0;
    float gain = 1.0f;
    std::vector<std::pair<double, float>> gainAutomation;
    std::vector<std::pair<double, float>> lowAutomation;
    std::vector<std::pair<double, float>> midAutomation;
    std::vector<std::pair<double, float>> highAutomation;
    std::vector<std::pair<double, float>> filterAutomation;
    std::vector<std::pair<double, float>> reverbAutomation;
    std::vector<std::pair<double, float>> echoAutomation;
    // Used only for a tempo re-export: the clip's material at the new tempo, rendered
    // from the source in one stretch. Without it the file is stretched (R3).
    std::shared_ptr<MixdownRedrive> redrive;
};

struct MixdownMasterSettings
{
    float gainDb = 0.0f;
    float fxX = 0.5f;
    float fxY = 0.0f;
    bool smartOn = false;
    int smartMode = 0;
    float smartAmount = 0.0f;
    // Below 0 dB: the master limiter (MasterLimiter.h, lookahead, true peak) holds
    // this ceiling, exactly as in playback. 0 dB or above means a neutral render
    // (stems, the printed master): no limiter, only a whole-file trim if a fixed-point
    // file would clip.
    float limiterCeilingDb = -1.0f;
    // Integrated loudness to aim the export at (BS.1770 / EBU R128), e.g. -14.
    // 0 = keep the level as performed. Needs the limiter (ceiling below 0 dB).
    double targetLufs = 0.0;
    std::vector<std::pair<double, float>> gainAutomation;
    std::vector<std::pair<double, float>> fxXAutomation;
    std::vector<std::pair<double, float>> fxYAutomation;
    std::vector<std::pair<double, float>> smartAmountAutomation;
    std::vector<std::pair<double, float>> smartModeAutomation;
    std::vector<std::pair<double, float>> smartOnAutomation;
    std::vector<std::pair<double, float>> limiterAutomation;
};

// One export as the window sees it: how far it is, what it is doing, and a way to
// stop it. Shared by the worker and the message thread.
struct ExportControl
{
    std::atomic<float> progress { 0.0f };       // 0 to 1
    std::atomic<bool> cancelled { false };
    void setStage (const juce::String& s) { const juce::ScopedLock l (lock); stage = s; }
    juce::String getStage() const { const juce::ScopedLock l (lock); return stage; }
private:
    juce::CriticalSection lock;
    juce::String stage;
};

class ArrangementMixdownJob final : public juce::ThreadPoolJob
{
public:
    ArrangementMixdownJob (
        juce::File destinationFile, double outputSampleRate,
        std::vector<MixdownClip> sourceClips,
        std::vector<MidiClipPlayer::SourceNote> sourceMidi,
        double sourceMidiBpm,
        std::array<float, MidiClipPlayer::numLanes> sourceMidiGains,
        MixdownMasterSettings sourceMaster,
        std::function<void (bool, juce::File, float)> completionCallback,
        double minimumLengthSeconds = 0.0, bool floatingPointOutput = false,
        std::vector<MidiClipPlayer::SourceExpression> sourceExpression = {},
        double renderStartSeconds = 0.0, double renderDurationSeconds = 0.0,
        std::vector<MidiClipPlayer::LaneInstrument> sourceInstruments = {},
        std::vector<MidiClipPlayer::LaneAutomation> sourceAutomation = {})
        : ThreadPoolJob ("StemDeck arrangement mixdown"),
          destination (std::move (destinationFile)),
          sampleRate (outputSampleRate > 0.0 ? outputSampleRate : 48000.0),
          clips (std::move (sourceClips)),
          midiNotes (std::move (sourceMidi)),
          midiBpm (sourceMidiBpm),
          midiGains (sourceMidiGains),
          master (sourceMaster),
          completion (std::move (completionCallback)),
          minimumLength (juce::jmax (0.0, minimumLengthSeconds)),
          floatOutput (floatingPointOutput),
          midiExpression (std::move (sourceExpression)),
          renderStart (juce::jmax (0.0, renderStartSeconds)),
          renderDuration (juce::jmax (0.0, renderDurationSeconds)),
          midiInstruments (std::move (sourceInstruments)),
          midiAutomation (std::move (sourceAutomation))
    {
    }

    ~ArrangementMixdownJob() override { removeRetimeFiles(); }

    // What the written file measures (BS.1770 / EBU R128), delivered on the message
    // thread just before the completion callback. Set before the job runs.
    struct LoudnessReport
    {
        double integratedLufs = -300.0, truePeakDb = -300.0, loudnessRange = 0.0;
        double gainDb = 0.0;                 // level change made to reach the target
        juce::int64 limiterGuardClips = 0;   // should be 0
    };
    std::function<void (const LoudnessReport&)> onLoudness;
    // Message thread: how far the tempo re-export's re-drives are (0..1), a few times a second.
    std::function<void (float)> onRedriveProgress;
    int redrivesRendered() const noexcept { return rendered; }

    // Optional. This render reports into `control` between the two fractions and
    // stops when it is cancelled. `alsoStopWhen` is for a render run inside another job.
    void setControl (std::shared_ptr<ExportControl> c, float from = 0.0f, float to = 1.0f, std::function<bool()> alsoStopWhen = {})
    { control = std::move (c); progressFrom = from; progressTo = to; outerStop = std::move (alsoStopWhen); }

    // The result, for a caller that runs runJob() itself instead of using callbacks.
    bool succeeded() const noexcept { return wasOk; }
    juce::int64 renderedSamples() const noexcept { return writtenSamples; }
    float renderedPeak() const noexcept { return writtenPeak; }
    const LoudnessReport& loudness() const noexcept { return report; }

    // Tempo re-export. The arrangement was performed at `performedBpm`; render it
    // at `targetBpm` with pitch unchanged. Every clip's source segment goes through
    // Rubber Band's offline R3 stretcher, and every time on the timeline (clip
    // starts, lengths, fades, all automation, the render window) is scaled by the
    // same ratio. MIDI is written in beats, so it follows by changing its tempo.
    //
    // The overload taking a tempo curve handles a take whose master tempo moved:
    // each stretch of the performance is mapped by its own tempo (TempoTimeMap),
    // so a 124 -> 126 take exported at 128 sits on one 128 grid throughout.
    //
    // If the build has no stretcher, the export FAILS rather than varispeeding,
    // because varispeed would change pitch with tempo.
    void setTempoRetime (double performedBpm, double targetBpm)
    {
        setTempoRetime (std::vector<std::pair<double, double>> { { 0.0, performedBpm } }, targetBpm);
    }
    void setTempoRetime (std::vector<std::pair<double, double>> performedTempo, double targetBpm)
    {
        timeMap = TempoTimeMap (std::move (performedTempo), targetBpm);
    }

    JobStatus runJob() override
    {
        struct RuntimeClip
        {
            MixdownClip spec;
            std::unique_ptr<juce::AudioFormatReader> reader;
            juce::AudioBuffer<float> sourceScratch;
            juce::int64 timelineStart = 0, timelineLength = 0;
            juce::int64 effectTailLength = 0;
            EQProcessor eq;
            FilterProcessor filter;
            std::unique_ptr<DeckFX> deckFx;
            bool dspEnabled = false;
        };

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
       #if JUCE_USE_MP3AUDIOFORMAT
        formats.registerFormat (new juce::MP3AudioFormat(), true);
       #endif

        if (! applyTempoRetime (formats))
            return finish (false, 0.0f);

        std::vector<RuntimeClip> runtime;
        runtime.reserve (clips.size());
        juce::int64 totalSamples = 0;
        for (const auto& clip : clips)
        {
            auto reader = std::unique_ptr<juce::AudioFormatReader> (
                formats.createReaderFor (clip.file));
            if (reader == nullptr || reader->sampleRate <= 0.0
                || clip.length <= 0.0)
                continue;
            RuntimeClip r;
            r.spec = clip;
            r.reader = std::move (reader);
            const int sourceChannels = juce::jlimit (
                1, 8, (int) r.reader->numChannels);
            const double sourceRatio = r.reader->sampleRate / sampleRate;
            r.sourceScratch.setSize (
                sourceChannels,
                juce::jmax (
                    32,
                    (int) std::ceil ((double) blockSize * sourceRatio)
                        + stemdeck::SincKernelTable::numTaps + 8),
                false, true, false);
            r.timelineStart = (juce::int64) std::llround (
                clip.timelineStart * sampleRate);
            r.timelineLength = (juce::int64) std::llround (
                clip.length * sampleRate);
            r.eq.prepare (sampleRate, 2);
            r.filter.prepare (sampleRate);
            if (! clip.reverbAutomation.empty() || ! clip.echoAutomation.empty())
            {
                r.deckFx = std::make_unique<DeckFX>();
                r.deckFx->prepare (sampleRate, 1);
            }
            r.dspEnabled = ! clip.lowAutomation.empty()
                        || ! clip.midAutomation.empty()
                        || ! clip.highAutomation.empty()
                        || ! clip.filterAutomation.empty()
                        || ! clip.reverbAutomation.empty()
                        || ! clip.echoAutomation.empty();
            const bool clipCanRing =
                (! clip.reverbAutomation.empty()
                 && clip.reverbAutomation.back().second > 0.0005f)
                || (! clip.echoAutomation.empty()
                    && clip.echoAutomation.back().second > 0.0005f);
            if (clipCanRing)
                r.effectTailLength = (juce::int64) std::llround (
                    6.0 * sampleRate);
            totalSamples = juce::jmax (
                totalSamples, r.timelineStart + r.timelineLength
                              + r.effectTailLength);
            runtime.push_back (std::move (r));
        }

        MidiClipPlayer midiPlayer;
        midiPlayer.prepare (sampleRate, blockSize);
        if (! midiPlayer.setSequence (midiNotes, midiExpression, midiBpm, midiInstruments, midiAutomation))
            return finish (false, 0.0f);
        for (int lane = 0; lane < MidiClipPlayer::numLanes; ++lane)
            midiPlayer.setLaneGain (lane, midiGains[(size_t) lane]);
        const bool midiCanRing = std::any_of(midiAutomation.begin(), midiAutomation.end(), [](const auto& lane)
        {const auto wet=[](const auto& points){return std::any_of(points.begin(),points.end(),[](const auto& p){return p.second>.0005f;});};return wet(lane.reverbAutomation)||wet(lane.echoAutomation);});
        totalSamples = juce::jmax (
            totalSamples,
            (juce::int64) std::llround (
                (midiPlayer.lengthSeconds() + (midiNotes.empty() ? 0.0 : 0.5 + (midiCanRing ? 6.0 : 0.0)))
                * sampleRate));
        const bool masterCanRing = master.fxY > 0.0005f
            || std::any_of (
                master.fxYAutomation.begin(), master.fxYAutomation.end(),
                [] (const auto& point) { return point.second > 0.0005f; });
        if (masterCanRing && totalSamples > 0)
            totalSamples += (juce::int64) std::llround (6.0 * sampleRate);

        totalSamples = juce::jmax (totalSamples, (juce::int64) std::llround (minimumLength * sampleRate));
        const auto firstOutputSample = (juce::int64) std::llround (renderStart * sampleRate);
        if (renderDuration > 0.0)
            totalSamples = firstOutputSample + (juce::int64) std::llround (renderDuration * sampleRate);

        if ((runtime.empty() && midiNotes.empty())
            || totalSamples <= firstOutputSample || stopping())
            return finish (false, 0.0f);

        juce::AudioBuffer<float> block (2, blockSize);
        MasterFx masterFx;
        SmartMaster smartMaster;
        masterFx.prepare (sampleRate, blockSize, 2);
        smartMaster.prepare (sampleRate);

        auto automationGainAt = [] (
            const std::vector<std::pair<double, float>>& points,
            double seconds)
        {
            if (points.empty()) return 1.0f;
            if (seconds <= points.front().first) return points.front().second;
            if (seconds >= points.back().first)  return points.back().second;
            const auto next = std::lower_bound (
                points.begin(), points.end(), seconds,
                [] (const auto& point, double time)
                {
                    return point.first < time;
                });
            const auto& b = *next;
            const auto& a = *(next - 1);
            const double span = juce::jmax (1.0e-9, b.first - a.first);
            const float alpha = (float) ((seconds - a.first) / span);
            return a.second + alpha * (b.second - a.second);
        };
        auto automationValueAt = [] (
            const std::vector<std::pair<double, float>>& points,
            double seconds, float fallback)
        {
            if (points.empty()) return fallback;
            if (seconds <= points.front().first) return points.front().second;
            if (seconds >= points.back().first) return points.back().second;
            const auto next = std::lower_bound (
                points.begin(), points.end(), seconds,
                [] (const auto& point, double time)
                {
                    return point.first < time;
                });
            const auto& b = *next;
            const auto& a = *(next - 1);
            const double span = juce::jmax (1.0e-9, b.first - a.first);
            const float alpha = (float) ((seconds - a.first) / span);
            return a.second + alpha * (b.second - a.second);
        };

        auto renderBlock = [&] (juce::int64 blockStart, int count)
        {
            block.clear();
            const juce::int64 blockEnd = blockStart + count;
            for (auto& r : runtime)
            {
                const juce::int64 sourceEnd =
                    r.timelineStart + r.timelineLength;
                const juce::int64 renderEnd =
                    sourceEnd + r.effectTailLength;
                const juce::int64 from =
                    juce::jmax (blockStart, r.timelineStart);
                const juce::int64 to =
                    juce::jmin (blockEnd, renderEnd);
                if (to <= from) continue;

                const double sourceRate = r.reader->sampleRate;
                const double ratio = sourceRate / sampleRate;
                const juce::int64 sinceClip = from - r.timelineStart;
                // Anchored in time, not at the rounded start: output sample `from` reads
                // the source at sourceStart + (from / rate - timelineStart). Rounding the
                // start and then reading from the unrounded source start played a clip that
                // begins between two samples up to half a sample off through the sinc
                // reader; a recording or a print (both in take time) came out -30 to -50 dB
                // away from itself (until 2026-12-18; StemDeckMixdownAlignment).
                double firstSource =
                    (r.spec.sourceStart + ((double) from / sampleRate - r.spec.timelineStart)) * sourceRate;
                if (const double whole = std::round (firstSource); std::abs (firstSource - whole) < 1.0e-6)
                    firstSource = whole;          // on a sample: read it as it is
                const int outputCount = (int) (to - from);
                const int sourceOutputCount = (int) juce::jmax<juce::int64> (
                    0, juce::jmin (to, sourceEnd) - from);
                const juce::int64 readStart =
                    juce::jmax<juce::int64> (
                        0, (juce::int64) std::floor (firstSource)
                               - stemdeck::SincKernelTable::halfWidth);
                const int readCount = juce::jlimit (
                    2, r.sourceScratch.getNumSamples(),
                    (int) std::ceil ((double) sourceOutputCount * ratio)
                        + stemdeck::SincKernelTable::numTaps + 4);
                const int sourceChannels =
                    juce::jlimit (1, 8, (int) r.reader->numChannels);
                auto& source = r.sourceScratch;
                source.clear();
                if (sourceOutputCount > 0 && ! r.reader->read (
                        &source, 0, readCount, readStart, true, true))
                    continue;

                for (int n = 0; n < outputCount; ++n)
                {
                    const double absoluteSource =
                        firstSource + (double) n * ratio;
                    const double local = absoluteSource - (double) readStart;
                    const double timeInClip =
                        (double) (sinceClip + n) / sampleRate;
                    float gain = r.spec.gain;
                    gain *= automationGainAt (
                        r.spec.gainAutomation,
                        (double) (from + n) / sampleRate);
                    if (r.spec.fadeIn > 0.0
                        && timeInClip < r.spec.fadeIn)
                        gain *= (float) (timeInClip / r.spec.fadeIn);
                    if (r.spec.fadeOut > 0.0
                        && timeInClip > r.spec.length - r.spec.fadeOut)
                        gain *= (float) juce::jlimit (
                            0.0, 1.0,
                            (r.spec.length - timeInClip)
                                / r.spec.fadeOut);

                    const int dest = (int) (from - blockStart) + n;
                    float left = 0.0f, right = 0.0f;
                    if (n < sourceOutputCount)
                    {
                        left = stemdeck::readSinc (source, 0, local);
                        right = stemdeck::readSinc (
                            source, juce::jmin (1, sourceChannels - 1), local);
                    }
                    if (r.dspEnabled)
                    {
                        const double absoluteSeconds =
                            (double) (from + n) / sampleRate;
                        r.eq.processSample (
                            left, right,
                            automationValueAt (
                                r.spec.lowAutomation,
                                absoluteSeconds, 0.0f),
                            automationValueAt (
                                r.spec.midAutomation,
                                absoluteSeconds, 0.0f),
                            automationValueAt (
                                r.spec.highAutomation,
                                absoluteSeconds, 0.0f));
                        r.filter.processSample (
                            left, right,
                            automationValueAt (
                                r.spec.filterAutomation,
                                absoluteSeconds, 0.0f));
                    }
                    left *= gain;
                    right *= gain;
                    if (! r.spec.reverbAutomation.empty()
                        || ! r.spec.echoAutomation.empty())
                        r.deckFx->processSample (
                            left, right,
                            automationValueAt (
                                r.spec.reverbAutomation,
                                (double) (from + n) / sampleRate, 0.0f),
                            automationValueAt (
                                r.spec.echoAutomation,
                                (double) (from + n) / sampleRate, 0.0f));
                    block.addSample (0, dest, left);
                    block.addSample (1, dest, right);
                }
            }
            midiPlayer.process (block, blockStart, count);
            const double blockSeconds = (double) blockStart / sampleRate;
            masterFx.process (
                block,
                automationValueAt (
                    master.fxXAutomation, blockSeconds, master.fxX),
                automationValueAt (
                    master.fxYAutomation, blockSeconds, master.fxY));
            for (int sample = 0; sample < count; ++sample)
            {
                const double seconds =
                    (double) (blockStart + sample) / sampleRate;
                const float gain = juce::Decibels::decibelsToGain (
                    automationValueAt (
                        master.gainAutomation, seconds,
                        master.gainDb));
                block.applyGain (sample, 1, gain);
            }
            smartMaster.process (
                block,
                (int) std::lround (automationValueAt (
                    master.smartModeAutomation, blockSeconds,
                    (float) master.smartMode)),
                automationValueAt (
                    master.smartOnAutomation, blockSeconds,
                    master.smartOn ? 1.0f : 0.0f) > 0.5f
                    ? automationValueAt (
                          master.smartAmountAutomation, blockSeconds,
                          master.smartAmount)
                    : 0.0f);
        };

        auto resetDsp = [&]
        {
            masterFx.reset();
            smartMaster.reset();
            midiPlayer.allNotesOff();
            for (auto& r : runtime)
            {
                r.eq.reset();
                r.filter.reset();
                if (r.deckFx != nullptr) r.deckFx->reset();
            }
        };
        const bool limit = master.limiterCeilingDb < 0.0f;
        const bool aim = limit && master.targetLufs < 0.0 && master.targetLufs > -70.0;
        MasterLimiter limiter;
        limiter.prepare (sampleRate);
        LoudnessAnalyzer meter;
        meter.prepare (sampleRate);
        auto ceilingAt = [&] (juce::int64 at)
        {
            return automationValueAt (master.limiterAutomation, (double) at / sampleRate, master.limiterCeilingDb);
        };

        // One pass over the whole render: gain, then (optionally) the limiter, then
        // the meter, then (optionally) the file. The limiter delays its output by its
        // latency; output is re-timed here so the file starts on the first sample and
        // the tail held in the lookahead is flushed at the end.
        float peak = 0.0f;
        // Loudness aiming usually takes four passes: measure, limit, correct, write.
        const int plannedPasses = aim ? 4 : (! limit && ! floatOutput) ? 2 : 1;
        int passesDone = 0;
        auto showProgress = [&] (juce::int64 pos)
        {
            if (control == nullptr) return;
            const float done = ((float) juce::jmin (passesDone, plannedPasses - 1) + (float) pos / (float) totalSamples) / (float) plannedPasses;
            const float now = progressFrom + (progressTo - progressFrom) * juce::jlimit (0.0f, 1.0f, done);
            if (now > control->progress.load()) control->progress = now;
        };
        auto pass = [&] (float gain, bool useLimiter, juce::AudioFormatWriter* out) -> bool
        {
            limiter.reset();
            meter.reset();
            peak = 0.0f;
            const int delay = useLimiter ? limiter.getLatencySamples() : 0;
            auto emit = [&] (juce::int64 firstInput, int count) -> bool
            {
                const int offset = (int) juce::jlimit<juce::int64> (0, count, firstOutputSample - firstInput);
                if (offset >= count) return true;
                const float* p[2] { block.getReadPointer (0, offset), block.getReadPointer (1, offset) };
                meter.process (p, 2, count - offset);
                peak = juce::jmax (peak, block.getMagnitude (offset, count - offset));
                return out == nullptr || out->writeFromAudioSampleBuffer (block, offset, count - offset);
            };
            for (juce::int64 pos = 0; pos < totalSamples; pos += blockSize)
            {
                if (stopping()) return false;
                const int count = (int) juce::jmin<juce::int64> (blockSize, totalSamples - pos);
                renderBlock (pos, count);
                if (gain != 1.0f) block.applyGain (0, count, gain);
                if (useLimiter)
                {
                    float* d[2] { block.getWritePointer (0), block.getWritePointer (1) };
                    limiter.processRaw (d, 2, count, ceilingAt (pos));
                }
                if (! emit (pos - delay, count)) return false;
                showProgress (pos);
            }
            if (delay > 0)
            {
                block.clear();
                float* d[2] { block.getWritePointer (0), block.getWritePointer (1) };
                limiter.processRaw (d, 2, delay, ceilingAt (totalSamples));
                if (! emit (totalSamples - delay, delay)) return false;
            }
            meter.finish();
            ++passesDone;
            return true;
        };

        float outputGain = 1.0f;
        if (aim)
        {
            // Measure, set the gain, measure again through the limiter (limiting takes
            // a little loudness off), correct. Every pass starts from the same state.
            if (! pass (1.0f, false, nullptr)) return finish (false, peak);
            const double measured = meter.integratedLufs();
            if (measured > -70.0)
            {
                double gainDb = juce::jlimit (-40.0, 24.0, master.targetLufs - measured);
                for (int attempt = 0; attempt < 3; ++attempt)
                {
                    resetDsp();
                    if (! pass ((float) juce::Decibels::decibelsToGain (gainDb), true, nullptr)) return finish (false, peak);
                    const double error = master.targetLufs - meter.integratedLufs();
                    if (std::abs (error) <= 0.05 || gainDb >= 24.0) break;
                    gainDb = juce::jlimit (-40.0, 24.0, gainDb + error);
                }
                outputGain = (float) juce::Decibels::decibelsToGain (gainDb);
            }
            passesDone = plannedPasses - 1;
            resetDsp();
        }
        else if (! limit && ! floatOutput)
        {
            // Neutral render: never boost; only trim the whole file if a fixed-point
            // file would clip. (Unchanged from before the limiter came to export.)
            for (juce::int64 pos = 0; pos < totalSamples; pos += blockSize)
            {
                if (stopping()) return finish (false, peak);
                const int count = (int) juce::jmin<juce::int64> (blockSize, totalSamples - pos);
                renderBlock (pos, count);
                showProgress (pos);
                const int offset = (int) juce::jlimit<juce::int64> (0, count, firstOutputSample - pos);
                for (int sample = offset; sample < count; ++sample)
                {
                    const float ceiling = juce::Decibels::decibelsToGain (ceilingAt (pos + sample));
                    const float magnitude = juce::jmax (std::abs (block.getSample (0, sample)), std::abs (block.getSample (1, sample)));
                    if (magnitude > ceiling) outputGain = juce::jmin (outputGain, ceiling / magnitude);
                }
            }
            ++passesDone;
            resetDsp();
        }

        destination.getParentDirectory().createDirectory();
        // Written beside the destination and moved into place when it is whole, so a
        // cancelled or failed export leaves an existing file as it was.
        juce::TemporaryFile temporary (destination);
        std::unique_ptr<juce::OutputStream> stream = temporary.getFile().createOutputStream();
        if (stream == nullptr)
            return finish (false, peak);
        auto* fileStream = static_cast<juce::FileOutputStream*> (stream.get());

        juce::WavAudioFormat wav;
        const auto writerOptions = juce::AudioFormatWriterOptions{}
                                       .withSampleRate (sampleRate)
                                       .withNumChannels (2)
                                       .withBitsPerSample (floatOutput ? 32 : 24)
                                       .withSampleFormat (floatOutput
                                           ? juce::AudioFormatWriterOptions::SampleFormat::floatingPoint
                                           : juce::AudioFormatWriterOptions::SampleFormat::integral);
        auto writer = wav.createWriterFor (stream, writerOptions);
        if (writer == nullptr)
            return finish (false, peak);

        if (! pass (outputGain, limit, writer.get()))
            return finish (false, peak);
        report.integratedLufs = meter.integratedLufs();
        report.truePeakDb = meter.truePeakDb();
        report.loudnessRange = meter.loudnessRange();
        report.gainDb = juce::Decibels::gainToDecibels (outputGain, -100.0f);
        report.limiterGuardClips = limit ? limiter.clippedSamples() : 0;
        // Finish the WAV header and surface late flush/disk-full errors before
        // the writer relinquishes its owned stream.
        const bool headerWritten = writer->flush();
        fileStream->flush();
        const bool writeFinished = headerWritten && fileStream->getStatus().wasOk();
        writer.reset();
        if (! writeFinished || ! temporary.overwriteTargetFileWithTemporary()) return finish (false, peak);
        writtenSamples = totalSamples - firstOutputSample;
        return finish (destination.existsAsFile(), peak);
    }

private:
    // Replace each clip with a key-locked stretched copy of just the segment it
    // plays, and scale the timeline. Memory: one clip segment at a time, decoded
    // to float (about 23 MB per stereo minute at 48 kHz, plus the stretched copy).
    bool applyTempoRetime (juce::AudioFormatManager& formats)
    {
        if (timeMap.isIdentity())
            return true;
        if (! stemdeck::offline::available())
            return false;

        const auto& m = timeMap;
        retimeDir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                        .getNonexistentChildFile ("SongboardTempoExport", {}, false);
        if (! retimeDir.createDirectory())
            return false;

        auto scale = [&m] (std::vector<std::pair<double, float>>& points)
        {
            for (auto& p : points) p.first = m.map (p.first);
        };

        // Re-drives first: one render per key, shared by every clip that names it.
        std::map<juce::String, juce::File> redrives;
        {
            std::vector<MixdownRedrive*> wanted;
            for (const auto& clip : clips)
                if (clip.redrive != nullptr && redrives.count (clip.redrive->key()) == 0)
                {
                    redrives[clip.redrive->key()] = juce::File();
                    wanted.push_back (clip.redrive.get());
                }
            double lastReport = 0.0;
            for (size_t i = 0; i < wanted.size(); ++i)
            {
                const auto out = retimeDir.getChildFile ("redrive-" + juce::String ((int) i) + ".flac");
                const auto total = (float) wanted.size();
                const auto report = [this, i, total, &lastReport] (float p)
                {
                    const double now = juce::Time::getMillisecondCounterHiRes();
                    if (! onRedriveProgress || now - lastReport < 250.0) return;
                    lastReport = now;
                    juce::MessageManager::callAsync ([f = onRedriveProgress, v = ((float) i + p) / total] { f (v); });
                };
                if (! wanted[i]->render (out, [this] { return stopping(); }, report))
                    return false;
                redrives[wanted[i]->key()] = out;
                ++rendered;
            }
        }

        int index = 0;
        for (auto& clip : clips)
        {
            if (stopping()) return false;
            if (clip.redrive != nullptr)
            {
                // Already at the new tempo: place it, do not stretch it.
                const auto file = redrives[clip.redrive->key()];
                const double inStart = clip.timelineStart, inEnd = clip.timelineStart + clip.length;
                const double outStart = m.map (inStart), outEnd = m.map (inEnd);
                clip.file = file;
                clip.sourceStart = m.map (clip.sourceStart);
                clip.fadeIn = clip.fadeIn > 0.0 ? m.map (inStart + clip.fadeIn) - outStart : 0.0;
                clip.fadeOut = clip.fadeOut > 0.0 ? outEnd - m.map (inEnd - clip.fadeOut) : 0.0;
                clip.length = outEnd - outStart;
                clip.timelineStart = outStart;
                for (auto* points : { &clip.gainAutomation, &clip.lowAutomation, &clip.midAutomation,
                                      &clip.highAutomation, &clip.filterAutomation, &clip.reverbAutomation,
                                      &clip.echoAutomation })
                    scale (*points);
                continue;
            }
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (clip.file));
            if (reader == nullptr || reader->sampleRate <= 0.0 || clip.length <= 0.0)
                continue;   // runJob skips these too
            const double rate = reader->sampleRate;
            const auto first = juce::jmax<juce::int64> (0, (juce::int64) std::llround (clip.sourceStart * rate));
            const auto count = juce::jmin<juce::int64> ((juce::int64) std::llround (clip.length * rate),
                                                        reader->lengthInSamples - first);
            if (count <= 0 || count > (juce::int64) std::numeric_limits<int>::max() / 2)
                return false;
            const int channels = juce::jlimit (1, 8, (int) reader->numChannels);
            juce::AudioBuffer<float> source (channels, (int) count);
            source.clear();
            if (! reader->read (&source, 0, (int) count, first, true, true))
                return false;
            reader.reset();

            // This clip's span of the time map: overall ratio plus a key frame at
            // every tempo change inside it.
            const double inStart = clip.timelineStart, inEnd = clip.timelineStart + clip.length;
            const double outStart = m.map (inStart), outEnd = m.map (inEnd);
            const double ratio = (outEnd - outStart) / clip.length;
            std::map<size_t, size_t> keyFrames;
            size_t lastIn = 0, lastOut = 0;
            for (const double t : m.breakpointsIn (inStart, inEnd))
            {
                const auto in = (size_t) std::llround ((t - inStart) * rate);
                const auto out = (size_t) std::llround ((m.map (t) - outStart) * rate);
                if (in > lastIn && out > lastOut && in < (size_t) count)
                {
                    keyFrames[in] = out;
                    lastIn = in; lastOut = out;
                }
            }

            juce::AudioBuffer<float> stretched;
            if (! stemdeck::offline::stretch (source, rate, ratio, stretched, keyFrames))
                return false;
            source.setSize (0, 0);

            const auto out = retimeDir.getChildFile ("clip-" + juce::String (index++) + ".wav");
            {
                std::unique_ptr<juce::OutputStream> stream = out.createOutputStream();
                if (stream == nullptr) return false;
                juce::WavAudioFormat wav;
                auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}
                                                               .withSampleRate (rate)
                                                               .withNumChannels (channels)
                                                               .withBitsPerSample (32)
                                                               .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
                if (writer == nullptr
                    || ! writer->writeFromAudioSampleBuffer (stretched, 0, stretched.getNumSamples())
                    || ! writer->flush())
                    return false;
            }

            clip.file = out;
            clip.sourceStart = 0.0;
            clip.fadeIn = clip.fadeIn > 0.0 ? m.map (inStart + clip.fadeIn) - outStart : 0.0;
            clip.fadeOut = clip.fadeOut > 0.0 ? outEnd - m.map (inEnd - clip.fadeOut) : 0.0;
            clip.length = juce::jmin (outEnd - outStart, (double) stretched.getNumSamples() / rate);
            clip.timelineStart = outStart;
            for (auto* points : { &clip.gainAutomation, &clip.lowAutomation, &clip.midAutomation,
                                  &clip.highAutomation, &clip.filterAutomation, &clip.reverbAutomation,
                                  &clip.echoAutomation })
                scale (*points);
        }

        for (auto* points : { &master.gainAutomation, &master.fxXAutomation, &master.fxYAutomation,
                              &master.smartAmountAutomation, &master.smartModeAutomation,
                              &master.smartOnAutomation, &master.limiterAutomation })
            scale (*points);
        for (auto& lane : midiAutomation)
            for (auto* points : { &lane.gainAutomation, &lane.lowAutomation, &lane.midAutomation,
                                  &lane.highAutomation, &lane.filterAutomation, &lane.reverbAutomation,
                                  &lane.echoAutomation })
                scale (*points);
        // Notes and expression are in beats at midiBpm, the master tempo the take
        // started at; they play at the target tempo.
        midiBpm /= m.initialSlope();
        minimumLength = m.map (minimumLength);
        const double renderEnd = renderStart + renderDuration;
        renderStart = m.map (renderStart);
        if (renderDuration > 0.0) renderDuration = m.map (renderEnd) - renderStart;
        return true;
    }

    void removeRetimeFiles()
    {
        if (retimeDir != juce::File() && retimeDir.isDirectory())
            retimeDir.deleteRecursively();
        retimeDir = juce::File();
    }

    bool stopping() const
    {
        return shouldExit() || (control != nullptr && control->cancelled.load()) || (outerStop && outerStop());
    }

    JobStatus finish (bool ok, float peak)
    {
        removeRetimeFiles();
        wasOk = ok;
        writtenPeak = peak;
        if (completion == nullptr && onLoudness == nullptr) return jobHasFinished;
        juce::MessageManager::callAsync (
            [callback = completion, ok, file = destination, peak, loudness = onLoudness, r = report]
            {
                if (ok && loudness) loudness (r);
                if (callback) callback (ok, file, peak);
            });
        return jobHasFinished;
    }

    juce::File destination;
    double sampleRate = 48000.0;
    // 512 keeps master/Smart-Master/FX automation within one ordinary DAW buffer
    // while the lane gain and captured channel DSP remain sample-accurate.
    static constexpr int blockSize = 512;
    std::vector<MixdownClip> clips;
    std::vector<MidiClipPlayer::SourceNote> midiNotes;
    double midiBpm = 120.0;
    std::array<float, MidiClipPlayer::numLanes> midiGains {};
    MixdownMasterSettings master;
    std::function<void (bool, juce::File, float)> completion;
    double minimumLength = 0.0;
    bool floatOutput = false;
    std::vector<MidiClipPlayer::SourceExpression> midiExpression;
    double renderStart = 0.0, renderDuration = 0.0;
    std::vector<MidiClipPlayer::LaneInstrument> midiInstruments;
    std::vector<MidiClipPlayer::LaneAutomation> midiAutomation;
    TempoTimeMap timeMap;   // identity = no re-time
    LoudnessReport report;
    juce::File retimeDir;
    int rendered = 0;
    std::shared_ptr<ExportControl> control;
    float progressFrom = 0.0f, progressTo = 1.0f;
    std::function<bool()> outerStop;
    bool wasOk = false;
    juce::int64 writtenSamples = 0;
    float writtenPeak = 0.0f;
};
} // namespace stemdeck::offline
