#pragma once
#include "StemPreparationSchedule.h"
#include "StemAudioResampling.h"

static void checkProgressiveStems()
{
    for (int sourceRate : { 48000, 96000 })
    {
        juce::AudioBuffer<float> source (1, sourceRate);
        for (int sample = 0; sample < sourceRate; ++sample)
            source.setSample (0, sample, 0.4f * std::sin (
                2.0 * juce::MathConstants<double>::pi * 997.0 * sample / sourceRate));
        const auto modelRate = stemdeck::convertStemRate (source, sourceRate, 44100, 44100);
        const auto restored = stemdeck::convertStemRate (modelRate, 44100, sourceRate, sourceRate);
        const auto frequency = [] (const juce::AudioBuffer<float>& audio, int rate)
        {
            int crossings = 0;
            const int first = rate / 10, last = rate * 9 / 10;
            for (int sample = first; sample < last; ++sample)
                if (audio.getSample (0, sample) <= 0.0f && audio.getSample (0, sample + 1) > 0.0f)
                    ++crossings;
            return (double) crossings * rate / (last - first);
        };
        check (modelRate.getNumSamples() == 44100 && restored.getNumSamples() == sourceRate
                   && restored.getNumChannels() == 2
                   && std::abs (frequency (modelRate, 44100) - 997.0) < 2.0
                   && std::abs (frequency (restored, sourceRate) - 997.0) < 2.0
                   && restored.getRMSLevel (0, sourceRate / 10, sourceRate / 2) > 0.25f,
               "model sample-rate boundary preserves pitch, stereo mapping and source duration at "
                   + juce::String (sourceRate) + " Hz");
    }

    std::vector<int64_t> preparationOrder { 2, 3, 4, 5, 0, 1 };
    stemdeck::prioritizeStemSegment (preparationOrder, 1, 4, 6);
    check (preparationOrder[1] == 4, "distant seek prepares the new playhead next");
    stemdeck::prioritizeStemSegment (preparationOrder, 2, 4, 6);
    check (preparationOrder[2] == 5,
           "already prepared playhead prioritizes forward coverage before stale earlier work");
    stemdeck::prioritizeStemSegment (preparationOrder, 3, 5, 6);
    check (preparationOrder[3] == 0, "preparation wraps after the forward region is covered");
    auto uniqueOrder = preparationOrder;
    std::sort (uniqueOrder.begin(), uniqueOrder.end());
    check (uniqueOrder == std::vector<int64_t> ({ 0, 1, 2, 3, 4, 5 }),
           "cue reprioritization neither repeats nor loses a segment");

    constexpr int length = 48000, blockSize = 256;
    auto original = std::make_shared<DeckPlayer::LoadedAudio>();
    original->audio.setSize (2, length);
    original->sourceSampleRate = 48000.0;
    for (int ch = 0; ch < 2; ++ch)
        juce::FloatVectorOperations::fill (original->audio.getWritePointer (ch), 0.4f, length);
    auto window = std::make_shared<ProgressiveStemBuffer::Window>();
    window->start = 1000;
    window->publishedMs = juce::Time::getMillisecondCounterHiRes() - 1000.0;
    for (auto& stem : window->stems)
    {
        stem.setSize (2, 15000);
        for (int ch = 0; ch < 2; ++ch)
            juce::FloatVectorOperations::fill (stem.getWritePointer (ch), 0.08f, 15000);
    }
    auto prepared = std::make_shared<ProgressiveStemBuffer>();
    prepared->sampleRate = 48000.0;
    prepared->windows.push_back (window);
    auto render = [&] (bool withStems, double position, std::array<float, 5> gains, bool keyLock = false)
    {
        DeckPlayer player;
        player.prepare (48000.0, blockSize, 2);
        player.setLoadedAudio (original);
        if (withStems)
            for (int lane = 1; lane < 5; ++lane)
            {
                auto audio = std::make_shared<DeckPlayer::LoadedAudio>();
                audio->audio.setSize (2, 1);
                audio->audio.clear();
                audio->logicalLengthSamples = length;
                audio->sourceSampleRate = 48000.0;
                audio->progressive = prepared;
                audio->progressiveStem = lane - 1;
                audio->originalMix = original;
                player.setStemAudio (lane, audio);
            }
        player.seekToSamples (position);
        TimePitchDecision pitch;
        pitch.pitchPreservingActive = keyLock;
        std::array<float, 5> pitches {};
        juce::AudioBuffer<float> output (2, blockSize);
        output.clear();
        player.process (output, 0, blockSize, true, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                        1.0f, pitch, gains, pitches, {});
        return output;
    };
    const std::array<float, 5> unity { 1, 1, 1, 1, 1 };
    auto compare = [&] (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, float scale)
    {
        float worst = 0;
        for (int i = 0; i < blockSize; ++i)
            worst = juce::jmax (worst, std::abs (a.getSample (0, i) - b.getSample (0, i) * scale));
        return worst < 0.00001f;
    };
    const auto baseline = render (false, 5000, unity);
    check (baseline.getMagnitude (0, blockSize) > 0.01f, "progressive fixture produces audio");
    check (compare (render (true, 5000, unity), baseline, 1.0f), "progressive unity exactly preserves original (no doubling)");
    check (compare (render (true, 5000, { 1, 0, 1, 1, 1 }), baseline, 0.8f), "prepared drum mute removes only isolated drums");
    check (compare (render (true, 5000, { 1, 0, 0, 0, 0 }), baseline, 0.0f), "all-stem mute also removes reconstruction residual");
    check (compare (render (true, 30000, unity), render (false, 30000, unity), 1.0f),
           "distant seek at unity retains original audio");
    for (bool keyLock : { false, true })
    {
        check (render (true, 30000, { 1, 0, 1, 1, 1 }, keyLock).getMagnitude (0, blockSize) < 0.00001f,
               "unprepared seek never resurrects a muted drum stem");
        check (render (true, 30000, { 1, 0, 0, 0, 0 }, keyLock).getMagnitude (0, blockSize) < 0.00001f,
               "all-stem mute stays silent outside preview coverage");
    }
    check (render (true, 1000, { 1, 0, 0, 0, 0 }).getMagnitude (0, blockSize) < 0.00001f,
           "coverage fade never leaks the original through all-stem mute");
    check (compare (render (true, 5000, { 0, 0, 0, 0, 0 }), baseline, 0.0f), "full-mix mute remains respected during preview");
    check (compare (render (true, 5000, unity, true), render (false, 5000, unity, true), 1.0f),
           "key-lock unity does not double progressive audio");
    check (prepared->weight (*window, 1000, window->publishedMs + 100) == 0.0f
        && prepared->weight (*window, 5000, window->publishedMs) == 0.0f,
           "new windows fade at publication and coverage edges");
}
