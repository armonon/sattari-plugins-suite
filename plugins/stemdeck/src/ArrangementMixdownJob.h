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
#include <algorithm>

namespace stemdeck::offline
{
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
};

struct MixdownMasterSettings
{
    float gainDb = 0.0f;
    float fxX = 0.5f;
    float fxY = 0.0f;
    bool smartOn = false;
    int smartMode = 0;
    float smartAmount = 0.0f;
    float limiterCeilingDb = -1.0f;
    std::vector<std::pair<double, float>> gainAutomation;
    std::vector<std::pair<double, float>> fxXAutomation;
    std::vector<std::pair<double, float>> fxYAutomation;
    std::vector<std::pair<double, float>> smartAmountAutomation;
    std::vector<std::pair<double, float>> smartModeAutomation;
    std::vector<std::pair<double, float>> smartOnAutomation;
    std::vector<std::pair<double, float>> limiterAutomation;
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
            || totalSamples <= firstOutputSample || shouldExit())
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
                const double firstSource =
                    r.spec.sourceStart * sourceRate
                    + (double) sinceClip * ratio;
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

        // First pass measures the edited mix. Do not boost quiet material; only
        // protect exports that exceed a -1 dBFS ceiling.
        float peak = 0.0f;
        float outputGain = 1.0f;
        for (juce::int64 pos = 0; pos < totalSamples;
             pos += blockSize)
        {
            if (shouldExit()) return finish (false, peak);
            const int count = (int) juce::jmin<juce::int64> (
                blockSize, totalSamples - pos);
            renderBlock (pos, count);
            // Warm the same DSP state as full-session playback, but measure and
            // write only the selected region. Envelopes keep absolute timing.
            const int offset = (int) juce::jlimit<juce::int64> (0, count, firstOutputSample - pos);
            if (offset < count)
                peak = juce::jmax (peak, block.getMagnitude (offset, count - offset));
            for (int sample = offset; sample < count; ++sample)
            {
                const double seconds = (double) (pos + sample) / sampleRate;
                const float ceiling = juce::Decibels::decibelsToGain (
                    automationValueAt (
                        master.limiterAutomation, seconds,
                        master.limiterCeilingDb));
                const float magnitude = juce::jmax (
                    std::abs (block.getSample (0, sample)),
                    std::abs (block.getSample (1, sample)));
                if (! floatOutput && magnitude > ceiling)
                    outputGain = juce::jmin (
                        outputGain, ceiling / magnitude);
            }
        }

        destination.getParentDirectory().createDirectory();
        destination.deleteFile();
        std::unique_ptr<juce::OutputStream> stream = destination.createOutputStream();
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

        // The measurement and write passes must begin from identical state.
        masterFx.reset();
        smartMaster.reset();
        midiPlayer.allNotesOff();
        for (auto& r : runtime)
        {
            r.eq.reset();
            r.filter.reset();
            if (r.deckFx != nullptr) r.deckFx->reset();
        }
        for (juce::int64 pos = 0; pos < totalSamples;
             pos += blockSize)
        {
            if (shouldExit()) return finish (false, peak);
            const int count = (int) juce::jmin<juce::int64> (
                blockSize, totalSamples - pos);
            renderBlock (pos, count);
            block.applyGain (0, count, outputGain);
            const int offset = (int) juce::jlimit<juce::int64> (0, count, firstOutputSample - pos);
            if (offset < count && ! writer->writeFromAudioSampleBuffer (
                    block, offset, count - offset))
                return finish (false, peak);
        }
        // Finish the WAV header and surface late flush/disk-full errors before
        // the writer relinquishes its owned stream.
        const bool headerWritten = writer->flush();
        fileStream->flush();
        const bool writeFinished = headerWritten && fileStream->getStatus().wasOk();
        writer.reset();
        if (! writeFinished) return finish (false, peak);
        return finish (destination.existsAsFile(), peak * outputGain);
    }

private:
    JobStatus finish (bool ok, float peak)
    {
        juce::MessageManager::callAsync (
            [callback = completion, ok, file = destination, peak]
            {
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
};
} // namespace stemdeck::offline
