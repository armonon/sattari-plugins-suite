#include "PluginProcessor.h"
#include "PreparedStartContract.h"
#include <cmath>
#include <cstdio>
#include <iterator>
#include <vector>

struct SchedulePlayHead : juce::AudioPlayHead
{
    double rate = 48000;
    juce::int64 sample = 0;
    bool playing = true;
    bool positionAvailable = true;
    mutable int positionQueries = 0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        ++positionQueries;
        if (! positionAvailable) return {};
        PositionInfo p;
        p.setTimeInSamples (sample); p.setTimeInSeconds (sample / rate);
        p.setIsPlaying (playing); p.setBpm (120); p.setPpqPosition (sample / rate * 2);
        return p;
    }
};

static bool hostPositionSnapshotContract()
{
    SattariAutoPitchAudioProcessor processor;
    SchedulePlayHead head;
    processor.setPlayHead (&head);
    processor.prepareToPlay (head.rate, 512);
    bool pass = true;
    for (bool offline : { false, true })
    for (bool available : { false, true })
    for (bool bypassed : { false, true })
    for (int frames : { 0, 64, 128, 257 })
    {
        processor.setNonRealtime (offline);
        head.positionAvailable = available;
        juce::AudioBuffer<float> block (2, frames);
        block.clear();
        juce::MidiBuffer midi;
        const auto before = head.positionQueries;
        if (bypassed) processor.processBlockBypassed (block, midi);
        else processor.processBlock (block, midi);
        pass &= head.positionQueries == before + 1;
        head.sample += frames;
    }
    // A missing playhead remains a valid unknown-transport callback, including
    // a zero-frame call. It must not leave a cached host pointer behind.
    processor.setPlayHead (nullptr);
    const auto before = head.positionQueries;
    for (int frames : { 0, 64, 128 })
    {
        juce::AudioBuffer<float> block (2, frames);
        block.clear();
        juce::MidiBuffer midi;
        processor.processBlock (block, midi);
        pass &= head.positionQueries == before;
        pass &= frames == 0 || std::isfinite (block.getMagnitude (0, frames));
    }
    std::printf ("%s one host snapshot per callback (realtime/offline, normal/bypass, empty/null, 0/64/128/257)\n",
                 pass ? "PASS" : "FAIL");
    return pass;
}

static std::vector<float> render (double rate, const std::vector<int>& sizes,
                                  bool bypassed, bool& valid, int stoppedSamples = 0,
                                  bool historyPlaying = false, bool poly = false)
{
    SattariAutoPitchAudioProcessor p;
    SchedulePlayHead head; head.rate = rate;
    p.setPlayHead (&head);
    auto& params = p.parameters();
    auto set = [&] (const char* id, float value)
    {
        auto* param = params.getParameter (id);
        param->setValueNotifyingHost (param->convertTo0to1 (value));
    };
    set ("midiTarget", 1); set ("autoKey", 0); set ("speed", 0.85f);
    set ("polyphonic", poly ? 1.0f : 0.0f);
    p.prepareToPlay (rate, *std::max_element (sizes.begin(), sizes.end()));
    head.playing = historyPlaying;
    for (int pos = 0; pos < stoppedSamples;)
    {
        const int n = std::min (127, stoppedSamples - pos);
        juce::AudioBuffer<float> warmup (2, n);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < n; ++i)
                warmup.setSample (ch, i, float (0.2 * std::sin ((pos+i)*0.031)));
        head.sample = historyPlaying ? pos : 0;
        juce::MidiBuffer midi;
        p.processBlock (warmup, midi);
        pos += n;
    }
    head.playing = true;
    const int total = 98304;
    std::vector<float> out (total);
    int iteration = 0;
    for (int pos = 0; pos < total;)
    {
        const int n = std::min (sizes[iteration++ % sizes.size()], total - pos);
        juce::AudioBuffer<float> block (2, n);
        for (int i = 0; i < n; ++i)
        {
            const double t = (pos+i) / rate;
            const double phase = juce::MathConstants<double>::twoPi * (219.0*t + 0.2*std::sin(31*t));
            const float value = float (0.2*std::sin(phase) + 0.05*std::sin(2*phase));
            block.setSample (0, i, value); block.setSample (1, i, value);
        }
        juce::MidiBuffer midi;
        if (pos <= 1234 && pos+n > 1234) midi.addEvent (juce::MidiMessage::noteOn (1, 57, (juce::uint8)100), 1234-pos);
        if (pos <= 56789 && pos+n > 56789) midi.addEvent (juce::MidiMessage::noteOff (1, 57), 56789-pos);
        head.sample = pos;
        if (bypassed) p.processBlockBypassed (block, midi);
        else p.processBlock (block, midi);
        for (int i = 0; i < n; ++i)
        {
            out[pos+i] = block.getSample (0,i);
            valid &= std::isfinite(out[pos+i]) && out[pos+i] == block.getSample (1,i);
        }
        pos += n;
    }
    valid &= std::abs (p.getKeyMapPlayheadSec() - (total-128)/rate) < 1e-9;
    // Reset must discard a partially collected quantum and queued old audio.
    juce::AudioBuffer<float> partial (2, 17); partial.clear(); juce::MidiBuffer midi;
    p.processBlock (partial, midi); p.reset();
    juce::AudioBuffer<float> silence (2, 128); silence.clear();
    p.processBlock (silence, midi);
    valid &= silence.getMagnitude (0,128) == 0;
    p.setPlayHead (nullptr);
    return out;
}

static bool polyResetLifecycleContract()
{
    SattariAutoPitchAudioProcessor p;
    SchedulePlayHead head; head.rate = 96000;
    p.setPlayHead (&head);
    auto set = [&] (const char* id, float value)
    {
        auto* parameter = p.parameters().getParameter (id);
        parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
    };
    set ("polyphonic", 1); set ("enableCorrection", 1); set ("xposeMode", 0); set ("xposeSemis", 0);
    set ("autoKey", 0);
    p.prepareToPlay (head.rate, 512);
    bool pass = true;
    auto run = [&] (int frames, bool bypassed = false)
    {
        juce::AudioBuffer<float> block (2, frames);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < frames; ++i)
                block.setSample (ch, i, 0.1f * float (std::sin ((head.sample + i) * 0.03)));
        juce::MidiBuffer midi;
        if (bypassed) p.processBlockBypassed (block, midi);
        else p.processBlock (block, midi);
    };
    auto expect = [&] (const char* label, uint64_t expected)
    {
        const auto actual = p.getResetCountForTesting();
        const bool ok = actual == expected;
        std::printf ("%s Poly reset lifecycle %s (actual=%llu expected=%llu)\n",
                     ok ? "PASS" : "FAIL", label,
                     (unsigned long long) actual, (unsigned long long) expected);
        pass &= ok;
    };
    auto fresh = [&]
    {
        p.setPlayHead (&head); head.playing = true; head.sample = 0;
        set ("polyphonic", 1); set ("enableCorrection", 1); set ("xposeMode", 0); set ("xposeSemis", 0);
        p.reset();
        return p.getResetCountForTesting();
    };
    auto count = p.getResetCountForTesting();
    run (64); expect ("prepared first start avoids duplicate reset", count);
    head.sample = 64;
    run (64); expect ("continuous partial quantum does not reset", count);
    head.sample = 4096;
    run (64); expect ("dirty playing seek resets", count + 1);

    count = fresh();
    run (0); run (64);
    expect ("explicit reset and zero-frame callback remain pristine", count);

    count = fresh(); head.playing = false;
    run (17); head.playing = true;
    run (64); expect ("stopped partial input forces playback reset", count + 1);

    count = fresh(); p.setPlayHead (nullptr);
    run (17); p.setPlayHead (&head);
    run (64); expect ("unknown-transport partial input forces reset", count + 1);

    count = fresh();
    run (17, true); head.sample = 4096;
    run (64); expect ("bypassed partial input forces seek reset", count + 1);

    count = fresh();
    juce::MemoryBlock state;
    p.getStateInformation (state);
    p.setStateInformation (state.getData(), int (state.getSize()));
    count = p.getResetCountForTesting();
    run (64); expect ("late state restore invalidates pristine state", count + 1);

    count = fresh(); set ("xposeMode", 1);
    run (64); expect ("late transpose selection forces reset", count + 1);
    count = fresh(); set ("xposeSemis", 5);
    run (64); expect ("late transpose amount forces reseeding", count + 1);
    count = fresh(); set ("enableCorrection", 0);
    run (64); expect ("late correction disable forces reset", count + 1);
    count = fresh(); set ("polyphonic", 0);
    run (64); expect ("late mono selection preserves legacy reset", count + 1);
    p.setPlayHead (nullptr);
    return pass;
}

static bool polyYinPrefixIntegrationContract()
{
    bool pass = true;
    for (double rate : { 44100.0, 48000.0, 96000.0 })
    for (bool offline : { false, true })
    for (const auto sizes : { std::vector<int> {64}, {128}, {7, 257, 31, 1024} })
    {
        SattariAutoPitchAudioProcessor full, split;
        full.setPolyYinPrefixEnabledForTesting (false);
        split.setPolyYinPrefixEnabledForTesting (true);
        SchedulePlayHead head;
        head.rate = rate;
        for (auto* p : { &full, &split })
        {
            p->setPlayHead (&head);
            p->setNonRealtime (offline);
            auto set = [&] (const char* id, float value)
            {
                auto* parameter = p->parameters().getParameter (id);
                parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
            };
            set ("polyphonic", 1); set ("autoKey", 1); set ("humanize", 0);
            set ("vocalRange", 7); set ("scale", 0); set ("scaleMode", 0); set ("keyRoot", 0);
            p->prepareToPlay (rate, 1024);
        }
        // Some events land after an early prefix, others inside a partially
        // collected quantum. Both processors receive identical host events.
        constexpr int events[] { 2048, 2176, 2304, 4224, 8320, 12416, 14464, 16640,
                                 18560, 20625, 24977, 28928, 32768 };
        int event = 0, iteration = 0;
        bool exact = true, silenceSkipped = true, onsetFallback = true;
        float peak = 0;
        for (int pos = 0; pos < 32768;)
        {
            auto setBoth = [&] (const char* id, float value)
            {
                for (auto* p : { &full, &split })
                {
                    auto* parameter = p->parameters().getParameter (id);
                    parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
                }
            };
            if (pos == 2048 || pos == 2176)
            {
                const auto stats = split.getPolyYinPrefixStatsForTesting();
                silenceSkipped &= stats.prepared == 0 && stats.consumed == 0 && stats.fallback == 0;
            }
            if (pos == 2304)
            {
                const auto stats = split.getPolyYinPrefixStatsForTesting();
                onsetFallback &= stats.prepared == 0 && stats.consumed == 0 && stats.fallback == 1;
            }
            if (pos == 4224) setBoth ("vocalRange", 4);
            if (pos == 8320) setBoth ("vocalRange", 7);
            if (pos == 12416) { setBoth ("polyphonic", 0); setBoth ("liveMode", 1); }
            if (pos == 14464) { setBoth ("polyphonic", 1); setBoth ("liveMode", 0); }
            if (pos == 16640) setBoth ("enableCorrection", 0);
            if (pos == 18560) setBoth ("enableCorrection", 1);
            if (pos == 20625) { full.reset(); split.reset(); }
            while (event < (int) std::size (events) && events[event] <= pos) ++event;
            const int count = std::min (sizes[iteration++ % sizes.size()], events[event] - pos);
            juce::AudioBuffer<float> original (2, count), candidate (2, count);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < count; ++i)
                {
                    const double t = (pos + i) / rate;
                    const float value = pos + i < 2176 ? 0.0f
                        : float (0.2 * std::sin (2 * juce::MathConstants<double>::pi * (ch == 0 ? 219.0 : 329.0) * t)
                               + 0.03 * std::sin (2 * juce::MathConstants<double>::pi * 55.0 * t));
                    original.setSample (ch, i, value);
                    candidate.setSample (ch, i, value);
                }
            head.sample = pos + (pos >= 24977 ? 40000 : 0);
            juce::MidiBuffer midiA, midiB;
            if (pos >= 28928)
            {
                full.processBlockBypassed (original, midiA);
                split.processBlockBypassed (candidate, midiB);
            }
            else
            {
                full.processBlock (original, midiA);
                split.processBlock (candidate, midiB);
            }
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < count; ++i)
                {
                    const float actual = candidate.getSample (ch, i);
                    exact &= std::isfinite (actual) && original.getSample (ch, i) == actual;
                    peak = std::max (peak, std::abs (actual));
                }
            const auto a = full.getDebugFrame(), b = split.getDebugFrame();
            exact &= a.voiced == b.voiced && a.detectedMidi == b.detectedMidi
                  && a.targetMidi == b.targetMidi && a.wantedCents == b.wantedCents
                  && a.appliedCents == b.appliedCents && a.confidence == b.confidence;
            pos += count;
        }
        const auto a = full.getPolyYinPrefixStatsForTesting(), b = split.getPolyYinPrefixStatsForTesting();
        const bool pathsCovered = a.prepared == 0 && a.consumed == 0 && a.fallback > 0
                               && b.prepared > 0 && b.consumed > 0 && b.fallback > 0;
        const bool ok = exact && silenceSkipped && onsetFallback && pathsCovered && peak > 0.01f;
        std::printf ("%s Poly YIN prefix/full exact PCM+tracker rate=%.0f offline=%d firstBlock=%d; silence=%d onset=%d prepared=%llu consumed=%llu fallback=%llu\n",
                     ok ? "PASS" : "FAIL", rate, offline, sizes.front(), silenceSkipped, onsetFallback,
                     (unsigned long long) b.prepared, (unsigned long long) b.consumed,
                     (unsigned long long) b.fallback);
        pass &= ok;
        full.setPlayHead (nullptr); split.setPlayHead (nullptr);
    }
    return pass;
}

static bool monoYinIdleHalfDispatchContract()
{
    bool pass = true;
    for (double rate : { 44100.0, 48000.0, 96000.0 })
    for (bool offline : { false, true })
    {
        SattariAutoPitchAudioProcessor processor;
        SchedulePlayHead head; head.rate = rate;
        auto set = [&] (const char* id, float value)
        {
            auto* parameter = processor.parameters().getParameter (id);
            parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
        };
        auto layout = processor.getBusesLayout();
        layout.inputBuses.getReference (0) = juce::AudioChannelSet::mono();
        layout.outputBuses.getReference (0) = juce::AudioChannelSet::mono();
        for (int bus = 1; bus < layout.inputBuses.size(); ++bus)
            layout.inputBuses.getReference (bus) = juce::AudioChannelSet::disabled();
        bool ok = processor.setBusesLayout (layout);
        for (const char* id : { "polyphonic", "liveMode", "neuralPitch", "followSongKey",
                               "autoKey", "humanize", "vocalRange", "style", "classicMode" })
            set (id, 0);
        set ("enableCorrection", 1);
        processor.setMonoYinBatchedEnabledForTesting (true);
        processor.setMonoYinPrefixEnabledForTesting (true);
        processor.setPlayHead (&head);
        processor.setNonRealtime (offline);
        processor.prepareToPlay (rate, 64);
        for (int callback = 0; callback < 8; ++callback)
        {
            head.sample = callback * 64;
            juce::AudioBuffer<float> audio (1, 64);
            for (int i = 0; i < 64; ++i)
                audio.setSample (0, i, float (0.18 * std::sin (
                    juce::MathConstants<double>::twoPi * 224.5 * (head.sample + i) / rate)));
            juce::MidiBuffer midi;
            const auto before = processor.getMonoYinPrefixStatsForTesting();
            const auto framesBefore = processor.getMonoYinBatchedFrameCountForTesting();
            processor.processBlock (audio, midi);
            const auto after = processor.getMonoYinPrefixStatsForTesting();
            const bool prepares = callback % 4 == 2; // sample % 256 == 128, no core quantum.
            const bool consumes = callback % 4 == 3; // Original analysis hop remains unchanged.
            ok &= after.prepared - before.prepared == (prepares ? 1u : 0u)
               && after.consumed - before.consumed == (consumes ? 1u : 0u)
               && after.fallback == before.fallback
               && processor.getMonoYinBatchedFrameCountForTesting() - framesBefore == (consumes ? 1u : 0u);
        }
        std::printf ("%s Mono YIN preparation dispatched on idle64 half rate=%.0f offline=%d\n",
                     ok ? "PASS" : "FAIL", rate, offline);
        pass &= ok;
        processor.setPlayHead (nullptr);
    }
    return pass;
}

static bool monoYinExactIntegrationContract()
{
    bool pass = true;
    for (double rate : { 44100.0, 48000.0, 96000.0 })
    for (bool offline : { false, true })
    for (int channels : { 1, 2 })
    for (const auto sizes : { std::vector<int> {64}, {128}, {7, 257, 31, 1024} })
    {
        SattariAutoPitchAudioProcessor scalar, batched;
        scalar.setMonoYinBatchedEnabledForTesting (false);
        batched.setMonoYinBatchedEnabledForTesting (true);
        SchedulePlayHead head; head.rate = rate;
        auto setBoth = [&] (const char* id, float value)
        {
            for (auto* p : { &scalar, &batched })
            {
                auto* parameter = p->parameters().getParameter (id);
                parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
            }
        };
        bool exact = true;
        for (auto* p : { &scalar, &batched })
        {
            auto layout = p->getBusesLayout();
            const auto main = channels == 1 ? juce::AudioChannelSet::mono()
                                             : juce::AudioChannelSet::stereo();
            layout.inputBuses.getReference (0) = main;
            layout.outputBuses.getReference (0) = main;
            for (int bus = 1; bus < layout.inputBuses.size(); ++bus)
                layout.inputBuses.getReference (bus) = juce::AudioChannelSet::disabled();
            exact &= p->setBusesLayout (layout);
            p->setPlayHead (&head);
            p->setNonRealtime (offline);
        }
        setBoth ("polyphonic", 0); setBoth ("liveMode", 0);
        setBoth ("neuralPitch", 0); setBoth ("followSongKey", 0);
        setBoth ("autoKey", 1); setBoth ("humanize", 0);
        setBoth ("vocalRange", 0); setBoth ("style", 0);
        setBoth ("classicMode", 0); setBoth ("enableCorrection", 1);
        setBoth ("scale", 0); setBoth ("scaleMode", 0); setBoth ("keyRoot", 0);
        for (auto* p : { &scalar, &batched }) p->prepareToPlay (rate, 1024);
        constexpr int events[] { 2048, 8321, 12288, 16401, 20480, 24576,
                                 28672, 32801, 36864, 40960, 45056, 49152 };
        int event = 0, iteration = 0;
        float peak = 0.0f;
        bool sawVoiced = false, sawCorrection = false;
        for (int pos = 0; pos < 49152;)
        {
            // Invalidate a completed early prefix while its quantum is partial.
            if (pos == 8321) setBoth ("vocalRange", 7);
            if (pos == 12288) { setBoth ("style", 1); setBoth ("classicMode", 1); }
            if (pos == 16401) { scalar.reset(); batched.reset(); }
            if (pos == 20480) { setBoth ("autoKey", 0); setBoth ("midiTarget", 1); }
            if (pos == 24576) setBoth ("vocalRange", 6);
            if (pos == 28672)
                for (auto* p : { &scalar, &batched })
                {
                    juce::MemoryBlock state;
                    p->getStateInformation (state);
                    auto* speed = p->parameters().getParameter ("speed");
                    speed->setValueNotifyingHost (speed->convertTo0to1 (0.1f));
                    p->setStateInformation (state.getData(), int (state.getSize()));
                }
            if (pos == 36864) { setBoth ("vocalRange", 0); setBoth ("enableCorrection", 0); }
            if (pos == 40960) setBoth ("enableCorrection", 1);
            while (event < (int) std::size (events) && events[event] <= pos) ++event;
            const int count = std::min (sizes[iteration++ % sizes.size()], events[event] - pos);
            juce::AudioBuffer<float> original (channels, count), candidate (channels, count);
            for (int ch = 0; ch < channels; ++ch)
                for (int i = 0; i < count; ++i)
                {
                    const double t = (pos + i) / rate;
                    const double fundamental = pos + i < 16384 ? 115.0 : pos + i < 32768 ? 219.0 : 440.0;
                    const double phase = 2 * juce::MathConstants<double>::pi
                        * (fundamental * t + 0.18 * std::sin (31.0 * t));
                    const float value = pos + i < 2048 ? 0.0f
                        : float (0.18 * std::sin (phase + ch * 0.13)
                               + 0.035 * std::sin (2 * phase) + 0.012 * std::sin (5 * phase));
                    original.setSample (ch, i, value);
                    candidate.setSample (ch, i, value);
                }
            head.sample = pos + (pos >= 32801 ? 40000 : 0);
            juce::MidiBuffer midiA, midiB;
            if (pos == 20480) midiA.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            if (pos == 40960) midiA.addEvent (juce::MidiMessage::noteOff (1, 60), 0);
            midiB = midiA;
            if (pos >= 45056)
            {
                scalar.processBlockBypassed (original, midiA);
                batched.processBlockBypassed (candidate, midiB);
            }
            else
            {
                scalar.processBlock (original, midiA);
                batched.processBlock (candidate, midiB);
            }
            for (int ch = 0; ch < channels; ++ch)
                for (int i = 0; i < count; ++i)
                {
                    const auto actual = candidate.getSample (ch, i);
                    exact &= std::isfinite (actual) && actual == original.getSample (ch, i);
                    peak = std::max (peak, std::abs (actual));
                }
            const auto a = scalar.getDebugFrame(), b = batched.getDebugFrame();
            exact &= a.voiced == b.voiced && a.detectedMidi == b.detectedMidi
                  && a.targetMidi == b.targetMidi && a.wantedCents == b.wantedCents
                  && a.appliedCents == b.appliedCents && a.confidence == b.confidence;
            sawVoiced |= b.voiced;
            sawCorrection |= b.voiced && std::abs (b.appliedCents) > 1.0;
            pos += count;
        }
        const auto prefix = batched.getMonoYinPrefixStatsForTesting();
        const auto scalarPrefix = scalar.getMonoYinPrefixStatsForTesting();
        const bool path = scalar.getMonoYinBatchedFrameCountForTesting() == 0
                       && batched.getMonoYinBatchedFrameCountForTesting() > 8
                       && prefix.prepared > 0 && prefix.consumed > 0 && prefix.fallback > 0
                       && scalarPrefix.prepared == 0 && scalarPrefix.consumed == 0;
        const bool ok = exact && path && sawVoiced && sawCorrection && peak > 0.01f;
        pass &= ok;
        std::printf ("%s Mono YIN scalar/batched exact PCM+tracker rate=%.0f offline=%d channels=%d firstBlock=%d voiced=%d correction=%d frames=%llu prefix=%llu/%llu/%llu\n",
                     ok ? "PASS" : "FAIL", rate, offline, channels, sizes.front(), sawVoiced, sawCorrection,
                     (unsigned long long) batched.getMonoYinBatchedFrameCountForTesting(),
                     (unsigned long long) prefix.prepared, (unsigned long long) prefix.consumed,
                     (unsigned long long) prefix.fallback);
        scalar.setPlayHead (nullptr); batched.setPlayHead (nullptr);
    }
    return pass;
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juce;
    bool pass = hostPositionSnapshotContract();
    pass &= polyResetLifecycleContract();
    pass &= polyYinPrefixIntegrationContract();
    pass &= monoYinIdleHalfDispatchContract();
    pass &= monoYinExactIntegrationContract();
    pass &= runPreparedStartContract();
    for (bool poly : { false, true })
    for (double rate : { 44100.0, 48000.0, 96000.0 })
        for (bool bypassed : { false, true })
        {
            const auto baseline = render (rate, {512}, bypassed, pass, 0, false, poly);
            const auto restarted = render (rate, {512}, bypassed, pass, 48017, false, poly);
            const bool restartEqual = baseline == restarted;
            std::printf ("%s %.0f Hz poly=%d bypass=%d restart after stopped input\n",
                         restartEqual ? "PASS" : "FAIL", rate, poly, bypassed);
            pass &= restartEqual;
            const auto relocated = render (rate, {512}, bypassed, pass, 48017, true, poly);
            const bool relocateEqual = baseline == relocated;
            std::printf ("%s %.0f Hz poly=%d bypass=%d relocate without host reset\n",
                         relocateEqual ? "PASS" : "FAIL", rate, poly, bypassed);
            pass &= relocateEqual;
            for (const auto sizes : { std::vector<int>{64}, {127}, {1024}, {7,257,31,1024} })
            {
                const auto candidate = render (rate, sizes, bypassed, pass, 0, false, poly);
                const bool equal = baseline == candidate;
                std::printf ("%s %.0f Hz poly=%d bypass=%d first-block=%d exact parity\n",
                             equal ? "PASS" : "FAIL", rate, poly, bypassed, sizes.front());
                pass &= equal;
            }
        }
    return pass ? 0 : 1;
}
