#include <juce_audio_processors/juce_audio_processors.h>
#include <cstdio>
#include <memory>

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

static bool setParameter (juce::AudioProcessor& processor, const char* id, float value)
{
    for (auto* parameter : processor.getParameters())
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (parameter))
            if (ranged->paramID == id)
            {
                ranged->setValueNotifyingHost (ranged->convertTo0to1 (value));
                return true;
            }
    std::fprintf (stderr, "Missing parameter: %s\n", id);
    return false;
}

int main()
{
    juce::ScopedJuceInitialiser_GUI initialise;
    std::printf ("{\"blockSize\":512,\"nonRealtime\":true,\"rates\":[");
    bool comma = false;
    for (const double rate : { 44100.0, 48000.0 })
        for (const bool hard : { false, true })
        {
            std::unique_ptr<juce::AudioProcessor> processor (createPluginFilter());
            if (! processor) return 1;
            // Match AutoPitchRender --file, without opening an audio device.
            const std::pair<const char*, float> parameters[] {
                { "vocalRange", 0.0f }, { "autoKey", 0.0f }, { "followSongKey", 0.0f },
                { "keyRoot", 0.0f }, { "scale", 2.0f }, { "scaleMode", 2.0f },
                { "neuralPitch", 1.0f }, { "liveEngine", 0.0f }, { "style", 0.0f },
                { "amount", 1.0f }, { "speed", hard ? 0.97f : 0.9f },
                { "enableCorrection", 1.0f }, { "doNoHarm", 0.0f },
                { "formantPreserve", 1.0f }, { "vibrato", hard ? 0.0f : 0.5f },
                { "classicMode", hard ? 1.0f : 0.0f }
            };
            for (const auto& parameter : parameters)
                if (! setParameter (*processor, parameter.first, parameter.second)) return 2;
            processor->setNonRealtime (true);
            processor->setRateAndBufferSizeDetails (rate, 512);
            processor->prepareToPlay (rate, 512);
            const int latency = processor->getLatencySamples();
            if (latency <= 0) return 3;
            std::printf ("%s{\"sampleRate\":%.0f,\"hard\":%s,\"latencySamples\":%d}",
                         comma ? "," : "", rate, hard ? "true" : "false", latency);
            comma = true;
            processor->releaseResources();
        }
    std::printf ("]}\n");
}
