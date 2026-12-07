#pragma once
#include <JuceHeader.h>
#include <sattari_audio_core/rack/SattariRackStateReader.h>
#include "HostedPlugins.h"

namespace sattari::modular
{
// Bound JUCE's recursive ValueTree/var decoder before it allocates. Modular's
// v1 schema uses scalar properties and PCM blobs, never arrays or objects.
// The walker is the shared rack reader; Modular supplies its size limits.
class StateReader
{
public:
    static sattari::rack::StateLimits limits()
    {
        sattari::rack::StateLimits l;
        l.maximumStateBytes = (size_t) HostedPlugins::maximumStateBytes;
        l.maximumBlobBytes = (size_t) HostedPlugins::maximumPluginBytes;
        return l;
    }
    static juce::ValueTree read (const void* data, size_t size) { return sattari::rack::StateReader::read (data, size, limits()); }
};
}
