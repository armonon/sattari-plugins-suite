#pragma once

// Check the entire acquisition period, not only a final verdict after seconds
// of silence. A single pitch class cannot establish a major/minor song key.
inline int runAutoKeyEvidenceContract()
{
    int failures = 0;
    {
        // The benchmark's sung-note profile selector must not change the
        // sidechain/full-mix detector. That path is independently qualified.
        std::array<SattariAutoPitchAudioProcessor, 2> processors;
        for (size_t i = 0; i < processors.size(); ++i)
        {
            auto& p = processors[i];
            auto layout = p.getBusesLayout();
            layout.inputBuses.set (1, juce::AudioChannelSet::stereo());
            if (! p.setBusesLayout (layout)) return 1;
            setParameter (p.parameters(), "autoKey", 1.0f);
            setParameter (p.parameters(), "followSongKey", 0.0f);
            p.setAutoKeyHistogramProfile (i == 0 ? 1 : 2);
            p.setNonRealtime (true);
            p.prepareToPlay (48000.0, 512);
        }
        int mismatches = 0;
        for (int start = 0; start < 48000 * 4; start += 512)
        {
            juce::AudioBuffer<float> source (4, 512);
            source.clear();
            for (int n = 0; n < 512; ++n)
            {
                const double t = (start + n) / 48000.0;
                float sample = 0.0f;
                for (const int note : { 60, 64, 67 })
                    sample += 0.1f * (float) std::sin (2.0 * juce::MathConstants<double>::pi * midiToHz (note) * t);
                source.setSample (2, n, sample);
                source.setSample (3, n, sample);
            }
            for (auto& p : processors)
            {
                juce::AudioBuffer<float> block;
                block.makeCopyOf (source);
                juce::MidiBuffer midi;
                p.processBlock (block, midi);
            }
            const auto a = processors[0].currentKeyOrigin();
            const auto b = processors[1].currentKeyOrigin();
            if (a.root != b.root || a.scale != b.scale || std::abs (a.confidence - b.confidence) > 1.0e-6f)
                ++mismatches;
        }
        std::cout << "AutoKey full-mix profile isolation: mismatched blocks=" << mismatches << "\n";
        failures += mismatches > 0 ? 1 : 0;

        // Compare a formerly active sidechain with a clean instance after the
        // 750 ms source hold expires. Both must hear the same fresh vocal history.
        processors[1].reset();
        processors[1].setAutoKeyHistogramProfile (1);
        int contaminatedBlocks = 0;
        for (int start = 0; start < 48000 * 3; start += 512)
        {
            juce::AudioBuffer<float> source (4, 512);
            source.clear();
            for (int n = 0; n < 512; ++n)
            {
                const int elapsed = start + n - 48000;
                if (elapsed < 0) continue;
                constexpr int notes[] = { 62, 66, 69, 66, 62, 69, 71, 69 };
                const int note = notes[(elapsed / 12000) % 8];
                const float sample = 0.3f * (float) std::sin (
                    2.0 * juce::MathConstants<double>::pi * midiToHz (note) * elapsed / 48000.0);
                source.setSample (0, n, sample);
                source.setSample (1, n, sample);
            }
            for (auto& p : processors)
            {
                juce::AudioBuffer<float> block;
                block.makeCopyOf (source);
                juce::MidiBuffer midi;
                p.processBlock (block, midi);
            }
            if (! processors[0].getLiveSnapshot().voiced || ! processors[1].getLiveSnapshot().voiced)
                continue;
            const auto a = processors[0].currentKeyOrigin();
            const auto b = processors[1].currentKeyOrigin();
            if (a.root != b.root || a.scale != b.scale || std::abs (a.confidence - b.confidence) > 1.0e-6f)
                ++contaminatedBlocks;
        }
        std::cout << "AutoKey sidechain-to-vocal isolation: mismatched blocks=" << contaminatedBlocks << "\n";
        failures += contaminatedBlocks > 0 ? 1 : 0;
    }
    for (const double rate : { 44100.0, 48000.0 })
    for (const int blockSize : { 64, 512 })
    for (const bool live : { false, true })
    {
        SattariAutoPitchAudioProcessor processor;
        auto& parameters = processor.parameters();
        setParameter (parameters, "autoKey", 1.0f);
        setParameter (parameters, "followSongKey", 0.0f);
        setParameter (parameters, "lowLatency", live ? 1.0f : 0.0f);
        processor.setNonRealtime (true);
        processor.prepareToPlay (rate, blockSize);
        int acceptedBlocks = 0;
        for (int root = 0; root < 12; ++root)
        {
            processor.reset();
            double phase = 0.0;
            // Near-boundary detuning exposes onset C->B classification that an
            // exactly tuned sine does not: the old margin briefly accepts E minor.
            const double hz = midiToHz (59 + root) * std::pow (2.0, 0.45 / 12.0);
            const double step = 2.0 * juce::MathConstants<double>::pi * hz / rate;
            for (int start = 0; start < (int) rate; start += blockSize)
            {
                const int count = juce::jmin (blockSize, (int) rate - start);
                juce::AudioBuffer<float> block (2, count);
                for (int i = 0; i < count; ++i)
                {
                    const float sample = 0.3f * (float) std::sin (phase);
                    phase += step;
                    block.setSample (0, i, sample);
                    block.setSample (1, i, sample);
                }
                juce::MidiBuffer midi;
                processor.processBlock (block, midi);
                if (processor.currentKeyOrigin().confidence >= SattariAutoPitchAudioProcessor::kMinBusKeyConfidence
                    || processor.effectiveCorrectionScale() != 2)
                    ++acceptedBlocks;
            }
        }
        std::cout << "AutoKey single-note acquisition: rate=" << rate << " block=" << blockSize
                  << " live=" << live << " false-accept blocks=" << acceptedBlocks << "\n";
        failures += acceptedBlocks > 0 ? 1 : 0;
        processor.releaseResources();
    }
    return failures == 0 ? 0 : 1;
}
