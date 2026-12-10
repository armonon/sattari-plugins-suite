#pragma once
#include "PluginProcessor.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>

namespace prepared_start_contract
{
using Processor = SattariAutoPitchAudioProcessor;

// MSVC has no setenv/unsetenv; an empty _putenv_s value removes the variable.
inline void setImagePrefaultDisabled (bool disabled)
{
   #if JUCE_WINDOWS
    _putenv_s ("SATTARI_AUTOPITCH_IMAGE_PREFAULT", disabled ? "0" : "");
   #else
    if (disabled) setenv ("SATTARI_AUTOPITCH_IMAGE_PREFAULT", "0", 1);
    else          unsetenv ("SATTARI_AUTOPITCH_IMAGE_PREFAULT");
   #endif
}

struct PlayHead : juce::AudioPlayHead
{
    double rate = 48000.0;
    juce::int64 sample = 0;
    bool playing = true;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p;
        p.setTimeInSamples (sample);
        p.setTimeInSeconds (sample / rate);
        p.setIsPlaying (playing);
        p.setBpm (120.0);
        p.setPpqPosition (2.0 * sample / rate);
        return p;
    }
};

inline bool set (Processor& p, const char* id, float value)
{
    auto* parameter = p.parameters().getParameter (id);
    if (parameter == nullptr)
    {
        std::printf ("FAIL Prepared start missing parameter %s\n", id);
        return false;
    }
    parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
    return true;
}

inline juce::MemoryBlock withSeed (const juce::MemoryBlock& source, juce::int64 seed)
{
    auto xml = juce::AudioProcessor::getXmlFromBinary (source.getData(), int (source.getSize()));
    if (xml == nullptr) return {};
    xml->setAttribute ("humanizeSeed", juce::String (seed));
    juce::MemoryBlock result;
    juce::AudioProcessor::copyXmlToBinary (*xml, result);
    return result;
}

inline bool configure (Processor& p)
{
    bool ok = true;
    for (const char* id : { "polyphonic", "xposeMode", "xposeSemis", "liveMode",
                           "liveProfile", "extremeLive", "liveEngine", "lowLatency",
                           "graphTimeCorrection", "autoKey", "followSongKey", "neuralPitch",
                           "harmonyMode", "classicMode", "style", "vocalRange", "keyRoot",
                           "scale", "scaleMode", "doNoHarm", "midiTarget" })
        ok &= set (p, id, 0.0f);
    ok &= set (p, "enableCorrection", 1.0f);
    ok &= set (p, "amount", 1.0f);
    ok &= set (p, "speed", 0.85f);
    // Nonzero humanize makes a reset's saved RNG seed observable in the audio.
    ok &= set (p, "humanize", 0.2f);
    p.setMonoYinBatchedEnabledForTesting (true);
    p.setMonoYinPrefixEnabledForTesting (true);
    return ok;
}

inline bool sameDouble (double a, double b)
{
    return std::isfinite (a) && std::isfinite (b)
        && std::memcmp (&a, &b, sizeof (double)) == 0;
}

inline bool sameFrame (const Processor::DebugFrame& a, const Processor::DebugFrame& b)
{
    return a.voiced == b.voiced
        && sameDouble (a.detectedMidi, b.detectedMidi)
        && sameDouble (a.targetMidi, b.targetMidi)
        && sameDouble (a.wantedCents, b.wantedCents)
        && sameDouble (a.appliedCents, b.appliedCents)
        && sameDouble (a.confidence, b.confidence);
}

inline void fill (juce::AudioBuffer<float>& buffer, int position, double rate)
{
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const double t = (position + i) / rate;
            // A detuned A with a small vibrato requires real correction. Input
            // depends only on sample position, never the host callback partition.
            const double phase = juce::MathConstants<double>::twoPi
                * (224.5 * t + 0.035 * std::sin (25.0 * t));
            const float value = float (0.18 * std::sin (phase + ch * 0.17)
                                      + 0.035 * std::sin (2.0 * phase)
                                      + 0.013 * std::sin (5.0 * phase));
            buffer.setSample (ch, i, value);
        }
}

// The processors use one identical callback schedule. Comparing schedules is
// already a separate contract; here only preparation/first-start policy differs.
inline bool renderAndCompare (const std::vector<Processor*>& processors, PlayHead& head,
                              const std::vector<int>& sizes, const char* label,
                              bool keepPcm, std::vector<float>* pcm = nullptr)
{
    constexpr int total = 49152;
    std::vector<juce::AudioBuffer<float>> blocks (processors.size());
    bool exact = true, voiced = false, correction = false, reported = false;
    float peak = 0.0f;
    if (keepPcm && pcm != nullptr) pcm->assign (size_t (total * 2), 0.0f);
    for (int position = 0, iteration = 0; position < total;)
    {
        const int count = std::min (sizes[size_t (iteration++) % sizes.size()], total - position);
        head.sample = position;
        for (size_t p = 0; p < processors.size(); ++p)
        {
            blocks[p].setSize (2, count);
            fill (blocks[p], position, head.rate);
            juce::MidiBuffer midi;
            processors[p]->processBlock (blocks[p], midi);
        }
        const auto referenceFrame = processors.front()->getDebugFrame();
        bool blockExact = true;
        for (size_t p = 0; p < processors.size(); ++p)
        {
            blockExact &= sameFrame (referenceFrame, processors[p]->getDebugFrame());
            for (int ch = 0; ch < 2; ++ch)
            {
                blockExact &= std::memcmp (blocks.front().getReadPointer (ch),
                                            blocks[p].getReadPointer (ch),
                                            size_t (count) * sizeof (float)) == 0;
                for (int i = 0; i < count; ++i)
                    blockExact &= std::isfinite (blocks[p].getSample (ch, i));
            }
        }
        if (! blockExact && ! reported)
        {
            std::printf ("FAIL Prepared start first PCM/tracker mismatch %s rate=%.0f sample=%d count=%d\n",
                         label, head.rate, position, count);
            reported = true;
        }
        exact &= blockExact;
        voiced |= referenceFrame.voiced;
        correction |= referenceFrame.voiced && std::abs (referenceFrame.appliedCents) > 1.0;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < count; ++i)
            {
                const float value = blocks.front().getSample (ch, i);
                peak = std::max (peak, std::abs (value));
                if (keepPcm && pcm != nullptr) (*pcm)[size_t (ch * total + position + i)] = value;
            }
        position += count;
    }
    bool paths = true;
    for (const auto* p : processors)
    {
        const auto stats = p->getMonoYinPrefixStatsForTesting();
        paths &= stats.prepared > 0 && stats.consumed > 0;
        paths &= p->getLatencySamples() == processors.front()->getLatencySamples();
    }
    const bool ok = exact && paths && voiced && correction && peak > 0.01f;
    if (! ok)
        std::printf ("FAIL Prepared start render guards %s exact=%d prefix=%d voiced=%d correction=%d peak=%.8g\n",
                     label, exact, paths, voiced, correction, peak);
    return ok;
}

inline bool pcmMatrix()
{
    bool pass = true;
    int rows = 0, repeated = 0;
    for (double rate : { 44100.0, 48000.0, 96000.0 })
    for (bool offline : { false, true })
    for (const auto sizes : { std::vector<int> {64}, {128}, {7, 257, 31, 1024} })
    for (int transport = 0; transport < 3; ++transport)
    {
        // 0 = reported playing; 1 = reported stopped; 2 = no playhead.
        // Offline with reported stopped deliberately exercises the processor's
        // existing offline-is-running convention, using an advancing clock.
        Processor oldStart, prepared, explicitReset;
        oldStart.setPreparedStartOptimizationEnabledForTesting (false);
        prepared.setPreparedStartOptimizationEnabledForTesting (true);
        explicitReset.setPreparedStartOptimizationEnabledForTesting (true);
        bool ok = configure (oldStart);
        juce::MemoryBlock saved;
        oldStart.getStateInformation (saved);
        saved = withSeed (saved, 0x1234567);
        ok &= saved.getSize() > 0;
        PlayHead head; head.rate = rate; head.playing = transport == 0;
        std::vector<Processor*> processors { &oldStart, &prepared, &explicitReset };
        for (auto* p : processors)
        {
            p->setStateInformation (saved.getData(), int (saved.getSize()));
            p->setMonoYinBatchedEnabledForTesting (true);
            p->setMonoYinPrefixEnabledForTesting (true);
            p->setPlayHead (transport == 2 ? nullptr : &head);
            p->setNonRealtime (offline);
            p->prepareToPlay (rate, 1024);
        }
        explicitReset.reset();
        const bool repeat = transport == 0 && sizes.front() == 128;
        std::vector<float> initial, afterPrepare;
        auto compare = [&] (const char* label, bool retain, std::vector<float>* audio)
        {
            std::array<std::uint64_t, 3> counts;
            for (size_t i = 0; i < processors.size(); ++i)
                counts[i] = processors[i]->getResetCountForTesting();
            bool same = renderAndCompare (processors, head, sizes, label, retain, audio);
            for (size_t i = 0; i < processors.size(); ++i)
            {
                const std::uint64_t wanted = i == 0 && transport != 2 && (head.playing || offline) ? 1 : 0;
                const auto actual = processors[i]->getResetCountForTesting() - counts[i];
                if (actual != wanted)
                    std::printf ("FAIL Prepared start path %s processor=%zu resetDelta=%llu expected=%llu\n",
                                 label, i, (unsigned long long) actual, (unsigned long long) wanted);
                same &= actual == wanted;
            }
            return same;
        };
        ok &= compare ("old/prepared/explicit", repeat, &initial);
        if (repeat)
        {
            for (auto* p : processors) p->prepareToPlay (rate, 1024);
            explicitReset.reset();
            ok &= compare ("repeat prepare", true, &afterPrepare);
            ok &= initial.size() == afterPrepare.size()
                && std::memcmp (initial.data(), afterPrepare.data(), initial.size() * sizeof (float)) == 0;
            ++repeated;
        }
        std::printf ("%s Prepared start exact PCM+tracker rate=%.0f offline=%d firstBlock=%d transport=%d repeat=%d\n",
                     ok ? "PASS" : "FAIL", rate, offline, sizes.front(), transport, repeat);
        pass &= ok; ++rows;
        for (auto* p : processors) p->setPlayHead (nullptr);
    }
    pass &= rows == 54 && repeated == 6;
    return pass;
}

inline bool lifecycle()
{
    Processor p;
    bool pass = configure (p);
    PlayHead head; head.rate = 96000.0;
    p.setPlayHead (&head);
    p.prepareToPlay (head.rate, 1024);
    juce::MemoryBlock base;
    p.getStateInformation (base);
    base = withSeed (base, 0x1234567);
    auto fresh = [&]
    {
        p.setStateInformation (base.getData(), int (base.getSize()));
        p.setPlayHead (&head); p.setNonRealtime (false);
        head.playing = true; head.sample = 0;
        p.reset();
        return p.getResetCountForTesting();
    };
    auto run = [&] (int frames, bool bypassed = false)
    {
        juce::AudioBuffer<float> buffer (2, frames);
        fill (buffer, int (head.sample), head.rate);
        juce::MidiBuffer midi;
        if (bypassed) p.processBlockBypassed (buffer, midi);
        else p.processBlock (buffer, midi);
    };
    auto expect = [&] (const char* label, std::uint64_t expected)
    {
        const auto actual = p.getResetCountForTesting();
        const bool ok = actual == expected;
        std::printf ("%s Prepared start lifecycle %s actual=%llu expected=%llu\n", ok ? "PASS" : "FAIL",
                     label, (unsigned long long) actual, (unsigned long long) expected);
        pass &= ok;
    };
    auto count = p.getResetCountForTesting();
    run (64); expect ("prepared first playback skips duplicate", count);
    head.sample = 64; run (64); expect ("continuous partial quantum", count);
    head.sample = 4096; run (64); expect ("dirty playing seek", count + 1);
    count = fresh();
    run (0); run (64); expect ("explicit reset and zero callback", count);
    count = fresh(); head.playing = false;
    run (0); head.playing = true; run (64); expect ("zero stopped callback stays pristine", count);
    count = fresh(); p.setPlayHead (nullptr);
    run (0); p.setPlayHead (&head); run (64); expect ("zero unknown callback stays pristine", count);
    count = fresh(); head.playing = false;
    run (17); head.playing = true; run (64); expect ("dirty stopped partial", count + 1);
    count = fresh(); p.setPlayHead (nullptr);
    run (17); p.setPlayHead (&head); run (64); expect ("dirty unknown partial", count + 1);
    count = fresh();
    run (17, true); head.sample = 4096; run (64); expect ("dirty bypassed partial seek", count + 1);
    count = fresh();
    p.setStateInformation (base.getData(), int (base.getSize()));
    run (64); expect ("late identical state still invalidates", count + 1);
    count = fresh();
    const auto changedSeed = withSeed (base, 0x7654321);
    pass &= changedSeed.getSize() > 0;
    p.setStateInformation (changedSeed.getData(), int (changedSeed.getSize()));
    run (64); expect ("late changed humanize seed invalidates", count + 1);
    for (const char* id : { "polyphonic", "xposeMode", "liveMode", "liveProfile", "extremeLive",
                           "lowLatency", "liveEngine", "graphTimeCorrection" })
    {
        count = fresh(); pass &= set (p, id, 1.0f);
        run (64); expect (id, count + 1);
    }
    count = fresh(); pass &= set (p, "enableCorrection", 0.0f);
    run (64); expect ("late correction disable", count + 1);
    count = fresh(); pass &= set (p, "xposeSemis", 5.0f);
    run (64); expect ("late transpose seed", count + 1);
    p.setPlayHead (nullptr);

    // A state restored after prepare must use its new humanize seed exactly as
    // an instance prepared from that state does; reset-count checks alone could
    // pass while seeding the RNG from the old project.
    Processor lateState, fromState;
    PlayHead seedHead; seedHead.rate = 96000.0;
    for (auto* instance : { &lateState, &fromState }) instance->setPlayHead (&seedHead);
    lateState.setStateInformation (base.getData(), int (base.getSize()));
    lateState.prepareToPlay (seedHead.rate, 1024);
    lateState.setStateInformation (changedSeed.getData(), int (changedSeed.getSize()));
    fromState.setStateInformation (changedSeed.getData(), int (changedSeed.getSize()));
    fromState.prepareToPlay (seedHead.rate, 1024);
    const bool seedExact = renderAndCompare ({ &lateState, &fromState }, seedHead,
                                             {7, 257, 31, 1024}, "late seed state", false);
    std::printf ("%s Prepared start changed-seed recall exact PCM+tracker\n", seedExact ? "PASS" : "FAIL");
    pass &= seedExact;
    lateState.setPlayHead (nullptr); fromState.setPlayHead (nullptr);
    return pass;
}

// Prepare-time image residency must be observable and audio-neutral. It may not
// change PCM, tracker state, reported latency or the pristine first-start reuse.
inline bool imagePrefault()
{
    bool pass = true;
    int rows = 0;
    for (double rate : { 48000.0, 96000.0 })
    for (const auto sizes : { std::vector<int> {64}, {128}, {7, 257, 31, 1024} })
    {
        Processor withPrefault, withoutPrefault;
        bool ok = configure (withPrefault);
        juce::MemoryBlock saved;
        withPrefault.getStateInformation (saved);
        saved = withSeed (saved, 0x1234567);
        ok &= saved.getSize() > 0;
        PlayHead head; head.rate = rate; head.playing = true;
        for (auto* p : { &withPrefault, &withoutPrefault })
        {
            p->setStateInformation (saved.getData(), int (saved.getSize()));
            p->setMonoYinBatchedEnabledForTesting (true);
            p->setMonoYinPrefixEnabledForTesting (true);
            p->setPreparedStartOptimizationEnabledForTesting (true);
            p->setPlayHead (&head);
            p->setNonRealtime (false);
            setImagePrefaultDisabled (p == &withoutPrefault);
            p->prepareToPlay (rate, 1024);
            setImagePrefaultDisabled (false);
        }
        const auto on = withPrefault.getImagePrefaultForTesting();
        const auto off = withoutPrefault.getImagePrefaultForTesting();
       #if defined(__APPLE__) && defined(__LP64__)
        const bool observed = on.imageFound && on.segments >= 1 && on.pages > 0 && on.bytes > 0;
       #else
        const bool observed = true;
       #endif
        const bool disabled = ! off.imageFound && off.pages == 0 && off.segments == 0;
        const auto resetsOn = withPrefault.getResetCountForTesting();
        const auto resetsOff = withoutPrefault.getResetCountForTesting();
        const bool exact = renderAndCompare ({ &withPrefault, &withoutPrefault }, head, sizes,
                                             "image prefault on/off", false);
        // The pristine prepared reset is reused by both: no reset during playback.
        const bool reuse = withPrefault.getResetCountForTesting() == resetsOn
                        && withoutPrefault.getResetCountForTesting() == resetsOff;
        ok &= observed && disabled && exact && reuse;
        std::printf ("%s Image prefault rate=%.0f firstBlock=%d observed=%d disabled=%d exact=%d reuse=%d segments=%d pages=%zu bytes=%zu\n",
                     ok ? "PASS" : "FAIL", rate, sizes.front(), observed, disabled, exact, reuse,
                     on.segments, on.pages, on.bytes);
        for (auto* p : { &withPrefault, &withoutPrefault }) p->setPlayHead (nullptr);
        pass &= ok; ++rows;
    }
    return pass && rows == 6;
}
} // namespace prepared_start_contract

inline bool runPreparedStartContract()
{
    const bool lifecycle = prepared_start_contract::lifecycle();
    const bool pcm = prepared_start_contract::pcmMatrix();
    const bool prefault = prepared_start_contract::imagePrefault();
    return lifecycle && pcm && prefault;
}
