#include "HostGraph.h"
#include <algorithm>

#include "PlatformSupport.h"

// The load dead man's pedal is per process (load_pedal-<pid>.txt). It used to be
// one shared load_pedal.txt, so any second process that started while another was
// opening a plug-in (the app and the plug-in in a DAW, or two tests under ctest -j2)
// read the in-flight load as a crash and quarantined that plug-in for good. Found
// 2026-12-12: Morph EQ was quarantined during a parallel contract run.
using stemdeck::platform::currentProcessId;
using stemdeck::platform::processIsRunning;

namespace
{
juce::File hostDataDirectory()
{
    auto dir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                   .getChildFile ("Sattari")
                   .getChildFile ("StemDeck")
                   .getChildFile ("HostGraph");
    dir.createDirectory();
    return dir;
}
}

static bool isSattariPluginFile (const juce::String& fileName);   // defined below
static bool isTrustedSattariDescription (
    const juce::PluginDescription& description)
{
    return isSattariPluginFile (description.name)
        || isSattariPluginFile (
            juce::File (description.fileOrIdentifier)
                .getFileNameWithoutExtension());
}

HostGraph::HostGraph()
{
    // Current JUCE API: do not use deprecated AudioPluginFormatManager::addDefaultFormats().
#if JucePlugin_Build_Standalone
    juce::addDefaultFormatsToManager (formatManager);
#else
    juce::addHeadlessDefaultFormatsToManager (formatManager);
#endif
    loadCache();

    // Instantiation can fail more violently than scanning. Arm a second dead-man's
    // pedal around every async load. If the app vanished before its callback, the
    // exact plugin is quarantined on the next launch instead of creating a crash loop.
    const auto quarantine = getLoadQuarantineFile();
    if (quarantine.existsAsFile())
        quarantinedPluginFiles.addLines (
            quarantine.loadFileAsString());
    // A pedal left by a process that is still running is a load in flight, not a
    // crash. Only a pedal whose process is gone (or the old shared, pid-less file)
    // quarantines its plug-in.
    for (const auto& loadPedal : hostDataDirectory().findChildFiles (
             juce::File::findFiles, false, "load_pedal*.txt"))
    {
        const auto name = loadPedal.getFileNameWithoutExtension();
        const long pid = name.containsChar ('-')
            ? name.fromLastOccurrenceOf ("-", false, false).getLargeIntValue() : 0;
        if (pid > 0 && (pid == currentProcessId() || processIsRunning (pid)))
            continue;
        const auto crashed = loadPedal.loadFileAsString().trim();
        if (crashed.isNotEmpty())
        {
            quarantinedPluginFiles.addIfNotAlreadyThere (crashed);
            quarantine.replaceWithText (
                quarantinedPluginFiles.joinIntoString ("\n"));
        }
        loadPedal.deleteFile();
    }

    // The cache may contain third-party descriptions; they are identities only and
    // are instantiated exclusively by PluginSandboxClient. Never list ourselves.
    for (const auto& d : knownPluginList.getTypes())
        if (d.name.containsIgnoreCase ("StemDeck")
            || d.name.containsIgnoreCase ("Songboard")
            || isPluginQuarantined (d))
            knownPluginList.removeType (d);
}

HostGraph::~HostGraph()
{
    aliveFlag->store (false, std::memory_order_release);
    getLoadDeadMansPedalFile().deleteFile();
    release();
}

bool HostGraph::standaloneHostingEnabled() const noexcept
{
#if JucePlugin_Build_Standalone
    return true;
#else
    return false;
#endif
}

juce::String HostGraph::chainId (Chain chain)
{
    switch (chain)
    {
        case Chain::deckA: return "deckA";
        case Chain::deckB: return "deckB";
        case Chain::deckC: return "deckC";
        case Chain::deckD: return "deckD";
        case Chain::mic: return "mic";
        case Chain::master: return "master";
        case Chain::stemFirst:
        case Chain::channelExtraFirst:
        case Chain::count: break;
    }
    if (isStemChain (chain))
    {
        static const char* const stems[] = { "drums", "bass", "music", "vocals" };
        const int n = (int) chain - (int) Chain::stemFirst;
        return juce::String ("deck") + juce::String::charToString ((juce_wchar) ('A' + n / kNumStemsPerDeck))
             + "." + stems[n % kNumStemsPerDeck];
    }
    if ((int) chain >= (int) Chain::channelExtraFirst
        && (int) chain < (int) Chain::count)
        return "channel" + juce::String (
            (int) chain - (int) Chain::channelExtraFirst + 5);
    return "unknown";
}

juce::String HostGraph::chainName (Chain chain)
{
    switch (chain)
    {
        case Chain::deckA: return "Channel A Plugin Chain";
        case Chain::deckB: return "Channel B Plugin Chain";
        case Chain::deckC: return "Channel C Plugin Chain";
        case Chain::deckD: return "Channel D Plugin Chain";
        case Chain::mic: return "Mic/Vocal Plugin Chain";
        case Chain::master: return "Master Plugin Chain";
        case Chain::stemFirst:
        case Chain::channelExtraFirst:
        case Chain::count: break;
    }
    if (isStemChain (chain))
    {
        static const char* const stems[] = { "Drums", "Bass", "Music", "Vocals" };
        const int n = (int) chain - (int) Chain::stemFirst;
        return "Channel " + juce::String::charToString ((juce_wchar) ('A' + n / kNumStemsPerDeck))
             + " " + stems[n % kNumStemsPerDeck] + " FX";
    }
    if ((int) chain >= (int) Chain::channelExtraFirst
        && (int) chain < (int) Chain::count)
        return "Channel " + juce::String::charToString (
            (juce_wchar) ('E' + (int) chain
                          - (int) Chain::channelExtraFirst))
            + " Plugin Chain";
    return "Plugin Chain";
}

HostGraph::ChainState& HostGraph::stateFor (Chain chain)
{
    return chains[(size_t) juce::jlimit (0, (int) Chain::count - 1, (int) chain)];
}

const HostGraph::ChainState& HostGraph::stateFor (Chain chain) const
{
    return chains[(size_t) juce::jlimit (0, (int) Chain::count - 1, (int) chain)];
}

void HostGraph::initialiseGraph (ChainState& state)
{
    const juce::ScopedLock lockEdit (state.editLock);   // edits: editLock, then graphLock
    const juce::ScopedLock lock (state.graphLock);
    state.graph.clear();
    state.pluginNodes.clear();
    state.taps.clear();
    state.builtInFactories.clear();
    state.structure.fetch_add (1, std::memory_order_release);
    state.pluginCountAtomic.store (0, std::memory_order_relaxed);
    state.inputNode = state.graph.addNode (std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor>
                                           (juce::AudioProcessorGraph::AudioGraphIOProcessor::audioInputNode));
    state.outputNode = state.graph.addNode (std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor>
                                            (juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode));

    state.graph.setPlayConfigDetails (currentChannels, currentChannels, currentSampleRate, currentBlockSize);

    if (state.inputNode != nullptr && state.outputNode != nullptr)
        for (int ch = 0; ch < currentChannels; ++ch)
            state.graph.addConnection ({ { state.inputNode->nodeID, ch }, { state.outputNode->nodeID, ch } });

    state.graph.prepareToPlay (currentSampleRate, currentBlockSize);
    sizeDryDelay (state);
    state.safetyBuffer.setSize (currentChannels, currentBlockSize,
                                false, true, false);
    state.outputFaulted.store (false, std::memory_order_relaxed);
    state.prepared = true;
    state.live = true;
}

void HostGraph::prepare (double sampleRate, int blockSize, int channels)
{
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    currentBlockSize = juce::jmax (1, blockSize);
    currentChannels = juce::jlimit (1, 8, channels);

    for (auto& chain : chains)
    {
        // First time: build the I/O pass-through graph.
        if (! chain.prepared) { initialiseGraph (chain); chain.live = true; }

        // Already built: KEEP the loaded plugins and just re-prepare them at the new
        // rate/size. Re-initialising here would destroy every loaded FX (and dangle
        // any open plugin editor) on each device / sample-rate change.
        else
        {
            const juce::ScopedLock lockEdit (chain.editLock);   // edits: editLock, then graphLock
            const juce::ScopedLock lock (chain.graphLock);
            chain.graph.setPlayConfigDetails (currentChannels, currentChannels, currentSampleRate, currentBlockSize);
            rebuildChainConnections (chain);   // taps follow a channel-count change
            chain.graph.prepareToPlay (currentSampleRate, currentBlockSize);
            sizeDryDelay (chain);
            chain.safetyBuffer.setSize (currentChannels, currentBlockSize,
                                        false, true, false);
            chain.outputFaulted.store (false, std::memory_order_relaxed);
            chain.live = true;
        }
        {
            const juce::ScopedLock lockEdit (chain.editLock);   // edits: editLock, then graphLock
            const juce::ScopedLock lock (chain.graphLock);
            for (auto& sandbox : chain.sandboxes)
                sandbox->prepare (currentSampleRate, currentBlockSize,
                                  currentChannels);
            sizeDryDelay (chain);
        }
    }
}

void HostGraph::release()
{
    for (auto& chain : chains)
    {
        // Serialise with processChain (audio thread) so it never reads prepared /
        // pluginNodes mid-teardown.
        const juce::ScopedLock lockEdit (chain.editLock);   // edits: editLock, then graphLock
        const juce::ScopedLock lock (chain.graphLock);
        chain.graph.releaseResources();
        // Deliberately NOT clearing the graph: releaseResources() runs on every audio
        // stop (device change, settings dialog, quit), and destroying the plugin
        // processors here leaves any open plugin editor window pointing at freed
        // memory — its next paint is a use-after-free. Plugins are only destroyed on
        // explicit removal / clearChain, where the editors are closed first.
        chain.live = false;
    }
}

bool HostGraph::resolveInsertMove (Chain chain, InsertMove& move, std::uint64_t wantedStableId, int fallbackParameterIndex) const
{
    const auto& state = stateFor (chain);
    const juce::ScopedLock lock (state.editLock);   // never the graph lock: a reader must not make the audio thread miss
    if (! state.sandboxes.empty() || ! juce::isPositiveAndBelow (move.insert, state.pluginNodes.size())) return false;
    const auto& node = state.pluginNodes.getReference (move.insert);
    auto* processor = node != nullptr ? node->getProcessor() : nullptr;
    if (processor == nullptr) return false;
    if (move.kind == InsertMove::Kind::parameter)
    {
        const auto& parameters = processor->getParameters();
        move.parameter = -1;
        for (int index = 0; index < parameters.size() && move.parameter < 0; ++index)
            if (parameters[index] != nullptr && stableParameterId (*parameters[index], index) == wantedStableId)
                move.parameter = index;
        if (move.parameter < 0 && juce::isPositiveAndBelow (fallbackParameterIndex, parameters.size())
            && parameters[fallbackParameterIndex] != nullptr)
            move.parameter = fallbackParameterIndex;
        if (move.parameter < 0) return false;
    }
    else
    {
        const auto it = state.taps.find (node->nodeID.uid);
        if (it == state.taps.end() || it->second == nullptr || dynamic_cast<BypassTap*> (it->second->getProcessor()) == nullptr)
            return false;
    }
    move.structure = state.structure.load (std::memory_order_acquire);
    return true;
}

bool HostGraph::queueInsertMove (Chain chain, const InsertMove& move) noexcept
{
    auto& state = stateFor (chain);
    if (state.pendingMoveCount >= kMaxPendingInsertMoves)
    {
        state.movesDropped.fetch_add (1, std::memory_order_relaxed);
        return false;
    }
    state.pendingMoves[(size_t) state.pendingMoveCount++] = move;
    return true;
}

void HostGraph::processChain (Chain chain, juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi)
{
    auto& state = stateFor (chain);
    if (emergencyBypass.load (std::memory_order_acquire))
    {
        if (state.pendingMoveCount > 0) state.movesDropped.fetch_add (state.pendingMoveCount, std::memory_order_relaxed);
        state.pendingMoveCount = 0;
        return;
    }

    const bool chainBypassed = state.chainBypassed.load (std::memory_order_relaxed);
    const float targetWet = chainBypassed ? 0.0f : juce::jlimit (
        0.0f, 1.0f, state.chainMix.load (std::memory_order_relaxed));
    // Fast path: with 16 stem chains added, an empty chain is the overwhelmingly common
    // case and must cost nothing. This atomic mirrors pluginNodes.size() and lets an
    // empty chain bail before touching the lock at all.
    if (state.pluginCountAtomic.load (std::memory_order_relaxed) == 0)
    {
        if (state.pendingMoveCount > 0) state.movesDropped.fetch_add (state.pendingMoveCount, std::memory_order_relaxed);
        state.pendingMoveCount = 0;
        return;
    }

    // Read prepared/pluginNodes under the lock — the message thread mutates both
    // (initialiseGraph, plugin load, release) while holding graphLock.
    const juce::ScopedTryLock lock (state.graphLock);
    if (! lock.isLocked())
    {
        // The graph is being changed. Play the dry signal, but delayed by the latency
        // the chain had, so the stem stays on the grid the compensation expects.
        state.dryDelay.processUnlocked (audio, audio.getNumChannels(), audio.getNumSamples(), state.lastLatency);
        const int fade = juce::jmin (64, audio.getNumSamples());
        for (int channel = 0; channel < audio.getNumChannels()
                              && channel < (int) state.lastOutputSample.size(); ++channel)
        {
            auto* samples = audio.getWritePointer (channel);
            const float previous = state.lastOutputSample[(size_t) channel];
            for (int i = 0; i < fade; ++i)
            {
                const float t = (float) (i + 1) / (float) fade;
                samples[i] = previous * (1.0f - t) + samples[i] * t;
            }
            if (audio.getNumSamples() > 0)
                state.lastOutputSample[(size_t) channel] = samples[audio.getNumSamples() - 1];
        }
        state.resumeFromDry = true;
        state.sinceResume = -state.lastLatency;
        state.lockMisses.fetch_add (1, std::memory_order_relaxed);
        // Moves handed over for this block wait for the next locked one: a block late.
        if (state.pendingMoveCount > 0) state.movesLate.fetch_add (state.pendingMoveCount, std::memory_order_relaxed);
        return;
    }

    // The moves handed over for this block, in order, before the inserts run. Only the
    // layout they were resolved against is trusted.
    if (state.pendingMoveCount > 0)
    {
        const auto structure = state.structure.load (std::memory_order_acquire);
        for (int m = 0; m < state.pendingMoveCount; ++m)
        {
            const auto& move = state.pendingMoves[(size_t) m];
            bool applied = false;
            if (move.structure == structure && juce::isPositiveAndBelow (move.insert, state.pluginNodes.size()))
                if (const auto& node = state.pluginNodes.getReference (move.insert); node != nullptr)
                {
                    if (move.kind == InsertMove::Kind::parameter)
                    {
                        if (auto* processor = node->getProcessor())
                            if (const auto& parameters = processor->getParameters(); juce::isPositiveAndBelow (move.parameter, parameters.size()))
                                if (auto* parameter = parameters[move.parameter])
                                {
                                    parameter->setValue (juce::jlimit (0.0f, 1.0f, move.value));
                                    applied = true;
                                }
                    }
                    else if (const auto it = state.taps.find (node->nodeID.uid); it != state.taps.end() && it->second != nullptr)
                        if (auto* tap = dynamic_cast<BypassTap*> (it->second->getProcessor()))
                        {
                            tap->setBypassed (move.value > 0.5f);
                            applied = true;
                        }
                }
            if (! applied) state.movesDropped.fetch_add (1, std::memory_order_relaxed);
        }
        state.pendingMoveCount = 0;
    }

    // Sandbox lifetime is protected by graphLock too. The audio callback still
    // never waits: a concurrent load/remove simply dry-bypasses this block.
    const bool sandboxed = ! state.sandboxes.empty();
    if (! sandboxed && (! state.prepared || ! state.live || state.pluginNodes.isEmpty()))
        return;

    // The host should honour the maximum block size supplied to prepare(), but
    // bypass safely if it does not. Without a complete dry copy we cannot recover
    // deterministically from invalid third-party output.
    if (audio.getNumChannels() > state.safetyBuffer.getNumChannels()
        || audio.getNumSamples() > state.safetyBuffer.getNumSamples())
        return;

    const int channelsToCopy = audio.getNumChannels();
    const int samplesToCopy = audio.getNumSamples();
    for (int channel = 0; channel < channelsToCopy; ++channel)
        state.safetyBuffer.copyFrom (channel, 0, audio, channel, 0, samplesToCopy);

    // The dry copy is delayed by the chain's latency, so the dry half of a blend,
    // a bypassed chain and the fault fallback all stay on the same grid as the wet
    // signal and as the other stems (whose compensation counts this latency).
    state.lastLatency = chainLatencyLocked (state);
    state.dryDelay.process (state.safetyBuffer, channelsToCopy, samplesToCopy, state.lastLatency);

    // A faulted chain plays its delayed dry signal: still aligned.
    if (! sandboxed && state.outputFaulted.load (std::memory_order_relaxed))
    {
        for (int channel = 0; channel < channelsToCopy; ++channel)
            audio.copyFrom (channel, 0, state.safetyBuffer, channel, 0, samplesToCopy);
        return;
    }

    // The chain keeps running while bypassed, so its latency, its internal state
    // and any tail carry on, and un-bypassing it does not jump. Bypass is a mix of 0.
    bool invalid = false;
    if (sandboxed)
    {
        for (size_t insert = 0; insert < state.sandboxes.size(); ++insert)
            if (insert >= state.sandboxBypassed.size()
                || ! state.sandboxBypassed[insert])
                state.sandboxes[insert]->process (audio, midi);
    }
    else
    {
        state.graph.processBlock (audio, midi);
        for (int channel = 0; channel < audio.getNumChannels() && ! invalid; ++channel)
        {
            const auto* samples = audio.getReadPointer (channel);
            for (int sample = 0; sample < audio.getNumSamples(); ++sample)
                if (! std::isfinite (samples[sample]) || std::abs (samples[sample]) > 32.0f)
                {
                    invalid = true;
                    break;
                }
        }
    }

    if (invalid)
    {
        for (int channel = 0; channel < channelsToCopy; ++channel)
            audio.copyFrom (channel, 0, state.safetyBuffer, channel, 0, samplesToCopy);
        state.outputFaulted.store (true, std::memory_order_release);
    }
    else
    {
        const float fromWet = state.smoothedChainMix;
        if (targetWet < 0.9999f || fromWet < 0.9999f)
            for (int channel = 0; channel < channelsToCopy; ++channel)
            {
                auto* wetSamples = audio.getWritePointer (channel);
                const auto* drySamples = state.safetyBuffer.getReadPointer (channel);
                if (targetWet <= 0.0f && fromWet <= 0.0f)
                {
                    juce::FloatVectorOperations::copy (wetSamples, drySamples, samplesToCopy);
                    continue;
                }
                for (int i = 0; i < samplesToCopy; ++i)
                {
                    const float t = (float) (i + 1) / (float) samplesToCopy;
                    const float mix = fromWet + (targetWet - fromWet) * t;
                    wetSamples[i] = wetSamples[i] * mix + drySamples[i] * (1.0f - mix);
                }
            }
        state.smoothedChainMix = targetWet;
    }

    if (state.resumeFromDry)
    {
        // Delayed dry until the inserts have seen `latency` samples of new input, then
        // a 64-sample fade into their output.
        constexpr int fade = 64;
        for (int channel = 0; channel < channelsToCopy; ++channel)
            for (int i = 0; i < samplesToCopy; ++i)
            {
                const int position = state.sinceResume + i;
                if (position >= fade) break;
                const float t = position < 0 ? 0.0f : (float) (position + 1) / (float) fade;
                audio.setSample (channel, i,
                    state.safetyBuffer.getSample (channel, i) * (1.0f - t)
                    + audio.getSample (channel, i) * t);
            }
        state.sinceResume += samplesToCopy;
        if (state.sinceResume >= fade) state.resumeFromDry = false;
    }
    for (int channel = 0; channel < channelsToCopy
                          && channel < (int) state.lastOutputSample.size(); ++channel)
        if (samplesToCopy > 0)
            state.lastOutputSample[(size_t) channel] = audio.getSample (channel, samplesToCopy - 1);
}

int HostGraph::chainLatencyLocked (const ChainState& state)
{
    if (! state.sandboxes.empty())
    {
        int latency = 0;
        for (int insert = 0; insert < (int) state.sandboxes.size(); ++insert)
            if (insert >= (int) state.sandboxBypassed.size()
                || ! state.sandboxBypassed[(size_t) insert])
                latency += state.sandboxes[(size_t) insert]->latencySamples();
        return latency;
    }
    if (! state.prepared || state.pluginNodes.isEmpty())
        return 0;
    // Serial chain: the graph reports the summed latency of its path.
    return juce::jmax (0, state.graph.getLatencySamples());
}

bool HostGraph::followLatencyChanges()
{
    bool changed = false;
    for (auto& state : chains)
    {
        // pluginNodes is only written on this thread, so reading it needs no lock;
        // the lock is taken only to rebuild.
        if (! state.live || state.pluginNodes.isEmpty()) continue;
        int summed = 0;
        for (const auto& node : state.pluginNodes)
            if (node != nullptr && node->getProcessor() != nullptr)
                summed += juce::jmax (0, node->getProcessor()->getLatencySamples());
        if (summed == juce::jmax (0, state.graph.getLatencySamples())) continue;
        const juce::ScopedLock lock (state.graphLock);
        state.graph.rebuild();
        sizeDryDelay (state);
        changed = true;
    }
    return changed;
}

void HostGraph::sizeDryDelay (ChainState& state)
{
    // Room for the chain's latency now, and for every insert's own report in case
    // the graph has not re-summed them yet. Never shrinks.
    int latency = chainLatencyLocked (state);
    int summed = 0;
    for (const auto& node : state.pluginNodes)
        if (node != nullptr && node->getProcessor() != nullptr)
            summed += juce::jmax (0, node->getProcessor()->getLatencySamples());
    for (const auto& sandbox : state.sandboxes)
        if (sandbox != nullptr) summed += juce::jmax (0, sandbox->latencySamples());
    state.dryDelay.reserve (currentChannels, juce::jmax (latency, summed), currentBlockSize);
}

juce::StringArray HostGraph::getSupportedPluginFormats() const
{
    juce::StringArray names;
    for (auto* format : formatManager.getFormats())
        if (format != nullptr)
            names.addIfNotAlreadyThere (format->getName());
    return names;
}

juce::String HostGraph::getStatusSummary() const
{
    auto formats = getSupportedPluginFormats();
    juce::String text = standaloneHostingEnabled()
        ? "Standalone HostGraph ready"
        : "HostGraph compiled headless for plugin builds; audio hosting is intended for Standalone";

    text += formats.isEmpty() ? "; no enabled plugin formats" : "; formats: " + formats.joinIntoString (", ");
    text += "; cached plugins: " + juce::String (knownPluginList.getNumTypes());
    if (! quarantinedPluginFiles.isEmpty())
        text += "; quarantined: "
             + juce::String (quarantinedPluginFiles.size());

    int loaded = 0;
    for (const auto& chain : chains)
        loaded += chain.pluginCountAtomic.load (std::memory_order_relaxed);
    const int faulted = getFaultedChainCount();
    text += "; loaded chain plugins: " + juce::String (loaded);
    if (faulted > 0)
        text += "; safety-bypassed chains: " + juce::String (faulted);
    return text;
}

int HostGraph::getFaultedChainCount() const
{
    int faulted = 0;
    for (const auto& chain : chains)
    {
        faulted += chain.outputFaulted.load (std::memory_order_relaxed) ? 1 : 0;
        const juce::ScopedTryLock lock (chain.graphLock);
        if (lock.isLocked())
            for (const auto& sandbox : chain.sandboxes)
                if (sandbox != nullptr && sandbox->hasCrashed()) ++faulted;
    }
    return faulted;
}

juce::Array<juce::PluginDescription> HostGraph::getKnownPlugins() const
{
    return knownPluginList.getTypes();
}

juce::File HostGraph::getCacheFile() const
{
    return hostDataDirectory().getChildFile ("known-plugins.xml");
}

juce::File HostGraph::getLoadDeadMansPedalFile() const
{
    return hostDataDirectory().getChildFile (
        "load_pedal-" + juce::String ((juce::int64) currentProcessId()) + ".txt");
}

juce::File HostGraph::getLoadQuarantineFile() const
{
    return hostDataDirectory().getChildFile ("load_quarantine.txt");
}

bool HostGraph::isPluginQuarantined (
    const juce::PluginDescription& description) const
{
    return quarantinedPluginFiles.contains (
        description.fileOrIdentifier);
}

bool HostGraph::loadCache()
{
    auto cache = getCacheFile();
    if (! cache.existsAsFile())
        return false;

    std::unique_ptr<juce::XmlElement> xml (juce::XmlDocument::parse (cache));
    if (! xml)
        return false;

    knownPluginList.recreateFromXml (*xml);
    return true;
}

bool HostGraph::saveCache() const
{
    if (auto xml = knownPluginList.createXml())
        return xml->writeTo (getCacheFile());
    return false;
}

juce::ValueTree HostGraph::createState() const
{
    juce::ValueTree root ("HOST_GRAPH");
    root.setProperty ("version", 3, nullptr);
    for (int chainIndex = 0; chainIndex < (int) Chain::count; ++chainIndex)
    {
        const auto chain = (Chain) chainIndex;
        const auto& state = stateFor (chain);
        const juce::ScopedLock lock (state.graphLock);
        juce::ValueTree chainSettings ("CHAIN");
        chainSettings.setProperty ("chain", chainIndex, nullptr);
        chainSettings.setProperty ("mix", state.chainMix.load (std::memory_order_relaxed), nullptr);
        chainSettings.setProperty ("bypassed", state.chainBypassed.load (std::memory_order_relaxed), nullptr);
        root.appendChild (chainSettings, nullptr);
        for (int insert = 0; insert < state.pluginNodes.size(); ++insert)
        {
            const auto node = state.pluginNodes.getReference (insert);
            if (node == nullptr) continue;
            auto* instance = dynamic_cast<juce::AudioPluginInstance*> (
                node->getProcessor());
            if (instance == nullptr) continue;

            juce::PluginDescription description;
            instance->fillInPluginDescription (description);
            auto xml = description.createXml();
            if (xml == nullptr) continue;

            juce::MemoryBlock pluginState;
            instance->getStateInformation (pluginState);
            juce::ValueTree item ("INSERT");
            item.setProperty ("chain", chainIndex, nullptr);
            item.setProperty ("order", insert, nullptr);
            item.setProperty ("description", xml->toString(), nullptr);
            item.setProperty (
                "state", pluginState.toBase64Encoding(), nullptr);
            item.setProperty (
                "bypassed", insertBypassed (state, node), nullptr);
            root.appendChild (item, nullptr);
        }
        for (int insert = 0; insert < (int) state.sandboxes.size(); ++insert)
            if (auto xml = state.sandboxDescriptions[(size_t) insert].createXml())
            {
                juce::ValueTree item ("INSERT");
                item.setProperty ("chain", chainIndex, nullptr);
                item.setProperty ("order", insert, nullptr);
                item.setProperty ("description", xml->toString(), nullptr);
                item.setProperty ("sandboxed", true, nullptr);
                item.setProperty (
                    "state",
                    state.sandboxes[(size_t) insert]
                        ->getStateSnapshot().toBase64Encoding(),
                    nullptr);
                item.setProperty ("bypassed",
                                  insert < (int) state.sandboxBypassed.size()
                                      && state.sandboxBypassed[(size_t) insert],
                                  nullptr);
                root.appendChild (item, nullptr);
            }
    }
    return root;
}

juce::StringArray HostGraph::restoreState (
    const juce::ValueTree& root)
{
    juce::StringArray messages;
    for (int chain = 0; chain < (int) Chain::count; ++chain)
        initialiseGraph (stateFor ((Chain) chain));

    if (! root.isValid() || root.getType() != juce::Identifier ("HOST_GRAPH"))
        return messages;

    for (int child = 0; child < root.getNumChildren(); ++child)
    {
        const auto item = root.getChild (child);
        if (item.getType() == juce::Identifier ("CHAIN"))
        {
            const int chainIndex = juce::jlimit (0, (int) Chain::count - 1,
                (int) item.getProperty ("chain", 0));
            auto& settings = stateFor ((Chain) chainIndex);
            settings.chainMix.store (juce::jlimit (0.0f, 1.0f,
                (float) item.getProperty ("mix", 1.0f)), std::memory_order_relaxed);
            settings.chainBypassed.store ((bool) item.getProperty ("bypassed", false),
                                           std::memory_order_relaxed);
            continue;
        }
        if (item.getType() != juce::Identifier ("INSERT"))
            continue;
        const int chainIndex = juce::jlimit (
            0, (int) Chain::count - 1,
            (int) item.getProperty ("chain", 0));
        const auto descriptionXml =
            item.getProperty ("description").toString();
        auto xml = juce::XmlDocument::parse (descriptionXml);
        juce::PluginDescription description;
        if (xml == nullptr || ! description.loadFromXml (*xml))
        {
            messages.add ("Skipped an insert with invalid plugin identity.");
            continue;
        }
        if (isPluginQuarantined (description))
        {
            messages.add (
                "Skipped unavailable/quarantined insert: "
                + description.name);
            continue;
        }

        if (! isTrustedSattariDescription (description))
        {
            auto& chainState = stateFor ((Chain) chainIndex);
            const juce::ScopedLock lockEdit (chainState.editLock);   // edits: editLock, then graphLock
            const juce::ScopedLock lock (chainState.graphLock);
            auto sandbox = std::make_unique<PluginSandboxClient>();
            sandbox->prepare (currentSampleRate, currentBlockSize,
                              currentChannels);
            juce::MemoryBlock sandboxState;
            if (sandboxState.fromBase64Encoding (
                    item.getProperty ("state").toString()))
                sandbox->setStateSnapshot (sandboxState);
            sandbox->launch (description, {});
            chainState.sandboxes.push_back (std::move (sandbox));
            chainState.sandboxDescriptions.push_back (description);
            chainState.sandboxBypassed.push_back (
                (bool) item.getProperty ("bypassed", false));
            sizeDryDelay (chainState);
            chainState.structure.fetch_add (1, std::memory_order_release);
            chainState.pluginCountAtomic.store (
                (int) chainState.sandboxes.size(), std::memory_order_relaxed);
            messages.add ("Restoring " + description.name
                          + " in isolated helper process");
            continue;
        }

        const auto pedal = getLoadDeadMansPedalFile();
        pedal.replaceWithText (description.fileOrIdentifier);
        juce::String error;
        auto instance = formatManager.createPluginInstance (
            description, currentSampleRate, currentBlockSize, error);
        if (instance == nullptr)
        {
            pedal.deleteFile();
            messages.add (
                "Could not restore " + description.name + ": " + error);
            continue;
        }

        juce::MemoryBlock pluginState;
        if (pluginState.fromBase64Encoding (
                item.getProperty ("state").toString())
            && pluginState.getSize() > 0)
            instance->setStateInformation (
                pluginState.getData(), (int) pluginState.getSize());

        auto& chainState = stateFor ((Chain) chainIndex);
        const juce::ScopedLock lockEdit (chainState.editLock);   // edits: editLock, then graphLock
        const juce::ScopedLock lock (chainState.graphLock);
        if (auto node = chainState.graph.addNode (std::move (instance)))
        {
            if (auto tap = tapFor (chainState, node))
                if (auto* bypass = dynamic_cast<BypassTap*> (tap->getProcessor()))
                    bypass->setBypassed ((bool) item.getProperty ("bypassed", false));
            chainState.pluginNodes.add (node);
            chainState.structure.fetch_add (1, std::memory_order_release);
            chainState.pluginCountAtomic.store (
                chainState.pluginNodes.size(),
                std::memory_order_relaxed);
            rebuildChainConnections (chainState);
            chainState.graph.setPlayConfigDetails (
                currentChannels, currentChannels,
                currentSampleRate, currentBlockSize);
            chainState.graph.prepareToPlay (
                currentSampleRate, currentBlockSize);
            sizeDryDelay (chainState);
            chainState.prepared = true;
            chainState.live = true;
            // Disarm only after state restoration and graph preparation both
            // survived. Those phases execute plugin code too.
            pedal.deleteFile();
            messages.add (
                "Restored " + description.name + " to "
                    + chainName ((Chain) chainIndex));
        }
        else
        {
            pedal.deleteFile();
            messages.add (
                "Could not attach " + description.name
                    + " to the audio graph.");
        }
    }
    return messages;
}

juce::AudioPluginFormat* HostGraph::findFormatByName (const juce::String& formatName) const
{
    for (auto* format : formatManager.getFormats())
        if (format != nullptr && format->getName().equalsIgnoreCase (formatName))
            return format;
    return nullptr;
}

HostGraph::ScanResult HostGraph::scanDefaultLocations (int maxPluginsPerFormat, bool recursive)
{
    ScanResult result;
    if (! PluginSandboxClient::scanInHelper (
            knownPluginList, result.messages, maxPluginsPerFormat, recursive))
        result.messages.add ("No third-party effects were returned by the sandbox scan");
    result.plugins = knownPluginList.getTypes();
    result.scannedFormats = getSupportedPluginFormats();
    result.blacklistedFiles = knownPluginList.getBlacklistedFiles();
    saveCache();
    return result;
}

void HostGraph::loadPluginToChainAsync (Chain chain,
                                        const juce::PluginDescription& description,
                                        LoadCallback callback)
{
    if (! isTrustedSattariDescription (description))
    {
        auto& state = stateFor (chain);
        const juce::ScopedLock lockEdit (state.editLock);   // edits: editLock, then graphLock
        const juce::ScopedLock lock (state.graphLock);
        if (! state.pluginNodes.isEmpty())
        {
            if (callback) callback (false,
                "Trusted and isolated effects cannot share one chain yet");
            return;
        }
        auto sandbox = std::make_unique<PluginSandboxClient>();
        sandbox->prepare (currentSampleRate, currentBlockSize,
                          currentChannels);
        auto* sandboxIdentity = sandbox.get();
        state.sandboxes.push_back (std::move (sandbox));
        state.sandboxDescriptions.push_back (description);
        state.sandboxBypassed.push_back (false);
        sizeDryDelay (state);
        state.structure.fetch_add (1, std::memory_order_release);
        state.pluginCountAtomic.store ((int) state.sandboxes.size(),
                                       std::memory_order_release);
        sandboxIdentity->launch (description,
            [this, target = chain, alive = aliveFlag,
             sandboxIdentity,
             completion = std::move (callback)]
            (bool ok, juce::String message) mutable
            {
                if (! alive->load (std::memory_order_acquire)) return;
                auto& targetState = stateFor (target);
                const juce::ScopedLock targetLockEdit (targetState.editLock);   // edits: editLock, then graphLock
                const juce::ScopedLock targetLock (targetState.graphLock);
                if (! ok)
                    for (int index = (int) targetState.sandboxes.size(); --index >= 0;)
                        if (targetState.sandboxes[(size_t) index].get() == sandboxIdentity)
                        {
                            targetState.sandboxes.erase (targetState.sandboxes.begin() + index);
                            targetState.sandboxDescriptions.erase (
                                targetState.sandboxDescriptions.begin() + index);
                            targetState.sandboxBypassed.erase (
                                targetState.sandboxBypassed.begin() + index);
                            break;
                        }
                targetState.structure.fetch_add (1, std::memory_order_release);
                targetState.pluginCountAtomic.store (
                    (int) targetState.sandboxes.size(),
                    std::memory_order_release);
                if (completion) completion (ok, message);
            });
        return;
    }
    {
        auto& state = stateFor (chain);
        const juce::ScopedLock lockEdit (state.editLock);   // edits: editLock, then graphLock
        const juce::ScopedLock lock (state.graphLock);
        if (! state.sandboxes.empty())
        {
            if (callback) callback (false,
                "Trusted and isolated effects cannot share one chain yet");
            return;
        }
    }
    if (isPluginQuarantined (description))
    {
        if (callback)
            callback (
                false, description.name
                    + " is quarantined because it crashed during a previous load.");
        return;
    }
    if (pluginLoadInFlight.exchange (true, std::memory_order_acq_rel))
    {
        if (callback)
            callback (false, "Another plugin is still loading. Try again shortly.");
        return;
    }

    const auto loadPedal = getLoadDeadMansPedalFile();
    loadPedal.replaceWithText (description.fileOrIdentifier);
    const auto target = chain;
    const auto alive = aliveFlag;
    formatManager.createPluginInstanceAsync (description, currentSampleRate, currentBlockSize,
        [this, target, completion = std::move (callback),
         requestedName = description.name, loadPedal, alive]
        (std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String& error) mutable
        {
            if (! alive->load (std::memory_order_acquire))
                return;
            pluginLoadInFlight.store (false, std::memory_order_release);
            if (instance == nullptr)
            {
                loadPedal.deleteFile();
                if (completion)
                    completion (false, error.isNotEmpty() ? error : "Could not instantiate " + requestedName);
                return;
            }

            auto& state = stateFor (target);
            if (! state.prepared)
                initialiseGraph (state);   // creates fresh input/output nodes (empty pass-through)

            const juce::ScopedLock lockEdit (state.editLock);   // edits: editLock, then graphLock
            const juce::ScopedLock lock (state.graphLock);
            // Append the new plugin to the END of the serial chain (a rack), rather
            // than replacing — so multiple Sattari FX stack in order.
            auto pluginNode = state.graph.addNode (std::move (instance));
            if (pluginNode != nullptr)
            {
                state.pluginNodes.add (pluginNode);
                state.structure.fetch_add (1, std::memory_order_release);
                state.pluginCountAtomic.store (state.pluginNodes.size(), std::memory_order_relaxed);
            }
            else
            {
                loadPedal.deleteFile();
                if (completion)
                    completion (false, "Could not attach "
                                       + requestedName
                                       + " to the audio graph.");
                return;
            }
            rebuildChainConnections (state);
            state.graph.setPlayConfigDetails (currentChannels, currentChannels, currentSampleRate, currentBlockSize);
            state.graph.prepareToPlay (currentSampleRate, currentBlockSize);
            sizeDryDelay (state);
            state.prepared = true;
            // prepareToPlay can execute arbitrary plugin code; keep the pedal
            // armed until the complete load path has survived.
            loadPedal.deleteFile();

            if (completion)
                completion (true, "Loaded " + requestedName + " into " + chainName (target));
        });
}

void HostGraph::clearChain (Chain chain)
{
    auto& state = stateFor (chain);
    {
        const juce::ScopedLock lockEdit (state.editLock);   // edits: editLock, then graphLock
        const juce::ScopedLock lock (state.graphLock);
        for (auto& sandbox : state.sandboxes) sandbox->stop();
        state.sandboxes.clear();
        state.sandboxDescriptions.clear();
        state.sandboxBypassed.clear();
    }
    initialiseGraph (state);
}

// Is this a Sattari-suite plugin file? We deliberately scan ONLY our own plugins:
// scanning arbitrary third-party VST3s in-process crashes the host (e.g. Serato
// Sample calls main-thread-only Text Input Services from the scan thread).
static bool isSattariPluginFile (const juce::String& fileName)
{
    static const char* const kAllow[] = { "AutoPitch", "Auto Pitch", "Metamorph", "Morph EQ",
                                          "Side Chain Master", "Sub Conjurer", "Vocal Prep" };
    if (fileName.containsIgnoreCase ("StemDeck")
        || fileName.containsIgnoreCase ("Songboard")) return false; // never host ourselves
    if (fileName.startsWithIgnoreCase ("Sattari")) return true;
    for (auto* a : kAllow) if (fileName.startsWithIgnoreCase (a)) return true;
    return false;
}

HostGraph::ScanResult HostGraph::scanSattariOnly()
{
    ScanResult result;
    auto* vst3 = findFormatByName ("VST3");
    if (vst3 == nullptr) { result.messages.add ("VST3 format unavailable"); return result; }
    result.scannedFormats.add ("VST3");

    // ── Dead man's pedal ────────────────────────────────────────────────────────
    // Scanning happens in-process, so a plugin that crashes on open takes the app
    // with it. Before opening a plugin we record its path; if that record survives
    // (i.e. we never got to clear it), that plugin crashed us last time — blacklist
    // it permanently so FX keeps working instead of dying on every launch.
    const auto dir       = getCacheFile().getParentDirectory();
    const auto pedal     = dir.getChildFile ("scan_pedal.txt");
    const auto blackFile = dir.getChildFile ("blacklist.txt");

    juce::StringArray blacklist;
    if (blackFile.existsAsFile()) blacklist.addLines (blackFile.loadFileAsString());
    if (pedal.existsAsFile())
    {
        const auto crashed = pedal.loadFileAsString().trim();
        if (crashed.isNotEmpty() && ! blacklist.contains (crashed))
        {
            blacklist.add (crashed);
            blackFile.replaceWithText (blacklist.joinIntoString ("\n"));
            result.messages.add ("Blacklisted (crashed last scan): " + juce::File (crashed).getFileName());
        }
        pedal.deleteFile();
    }

    for (const auto& d : stemdeck::platform::vst3Folders())
    {
        if (! d.isDirectory()) continue;
        for (const auto& entry : juce::RangedDirectoryIterator (d, false, "*.vst3",
                                                                juce::File::findFilesAndDirectories))
        {
            const auto file = entry.getFile();
            if (! isSattariPluginFile (file.getFileNameWithoutExtension())) continue;

            const auto path = file.getFullPathName();
            if (blacklist.contains (path)) { result.blacklistedFiles.add (file.getFileName()); continue; }

            pedal.replaceWithText (path);          // arm: if we die here, it's this one
            juce::OwnedArray<juce::PluginDescription> found;
            vst3->findAllTypesForFile (found, path);
            pedal.deleteFile();                     // survived: disarm

            for (auto* pd : found)
                if (pd != nullptr
                    && ! pd->name.containsIgnoreCase ("StemDeck")
                    && ! pd->name.containsIgnoreCase ("Songboard"))
                {
                    knownPluginList.addType (*pd);
                    result.plugins.add (*pd);
                }
        }
    }

    result.messages.add ("Sattari-only scan: " + juce::String (result.plugins.size()) + " plugin(s)");
    saveCache();
    return result;
}

// Wire input -> plugin[0] -> plugin[1] -> ... -> output in series (empty = passthrough).
void HostGraph::rebuildChainConnections (ChainState& state)
{
    std::vector<juce::AudioProcessorGraph::Node::Ptr> inserts, taps;
    for (auto& p : state.pluginNodes)
        if (p != nullptr) { inserts.push_back (p); taps.push_back (tapFor (state, p)); }
    // Taps whose insert is gone go with it.
    for (auto it = state.taps.begin(); it != state.taps.end();)
    {
        const bool used = std::any_of (inserts.begin(), inserts.end(),
                                       [&] (const auto& p) { return p->nodeID.uid == it->first; });
        if (used) { ++it; continue; }
        if (it->second != nullptr) state.graph.removeNode (it->second->nodeID);
        it = state.taps.erase (it);
    }
    wireChain (state.graph, state.inputNode, inserts, taps, state.outputNode, currentChannels);
}

juce::AudioProcessorGraph::Node::Ptr HostGraph::tapFor (ChainState& state, const juce::AudioProcessorGraph::Node::Ptr& insert)
{
    if (insert == nullptr) return nullptr;
    bool wasBypassed = false;
    if (const auto it = state.taps.find (insert->nodeID.uid); it != state.taps.end() && it->second != nullptr)
    {
        auto* tap = dynamic_cast<BypassTap*> (it->second->getProcessor());
        if (tap != nullptr && tap->getChannels() == currentChannels) return it->second;
        wasBypassed = tap != nullptr && tap->isBypassed();
        state.graph.removeNode (it->second->nodeID);
        state.taps.erase (it);
    }
    auto made = std::make_unique<BypassTap> (currentChannels);
    made->setBypassed (wasBypassed);
    auto node = state.graph.addNode (std::move (made));
    if (node != nullptr) state.taps[insert->nodeID.uid] = node;
    return node;
}

bool HostGraph::insertBypassed (const ChainState& state, const juce::AudioProcessorGraph::Node::Ptr& insert)
{
    if (insert == nullptr) return false;
    const auto it = state.taps.find (insert->nodeID.uid);
    if (it == state.taps.end() || it->second == nullptr) return false;
    const auto* tap = dynamic_cast<const BypassTap*> (it->second->getProcessor());
    return tap != nullptr && tap->isBypassed();
}

int HostGraph::getChainLatencySamples (Chain chain) const
{
    auto& state = stateFor (chain);
    const juce::ScopedLock lock (state.editLock);   // never the graph lock: a reader must not make the audio thread miss
    // A bypassed chain still delays by this much (processChain), so the stem
    // compensation built on it does not change when the chain is bypassed.
    return chainLatencyLocked (state);
}

int HostGraph::getChainPluginCount (Chain chain) const
{
    return stateFor (chain).pluginCountAtomic.load (std::memory_order_acquire);
}

juce::String HostGraph::getChainPluginName (Chain chain, int index) const
{
    const auto& state = stateFor (chain);
    const juce::ScopedLock lock (state.editLock);   // never the graph lock: a reader must not make the audio thread miss
    if (! state.sandboxes.empty())
        return juce::isPositiveAndBelow (index, (int) state.sandboxes.size())
                   ? state.sandboxes[(size_t) index]->pluginName() + " (Isolated)"
                   : juce::String();
    if (! juce::isPositiveAndBelow (index, state.pluginNodes.size())) return {};
    if (auto* proc = state.pluginNodes[index]->getProcessor()) return proc->getName();
    return {};
}

juce::AudioProcessor* HostGraph::getChainPluginProcessor (Chain chain, int index) const
{
    const auto& state = stateFor (chain);
    const juce::ScopedLock lock (state.editLock);   // never the graph lock: a reader must not make the audio thread miss
    if (! state.sandboxes.empty()) return nullptr;
    if (! juce::isPositiveAndBelow (index, state.pluginNodes.size())) return nullptr;
    return state.pluginNodes[index]->getProcessor();
}

void HostGraph::moveChainPlugin (Chain chain, int fromIndex, int toIndex)
{
    auto& state = stateFor (chain);
    const juce::ScopedLock lockEdit (state.editLock);   // edits: editLock, then graphLock
    const juce::ScopedLock lock (state.graphLock);
    if (! state.sandboxes.empty())
    {
        const int n = (int) state.sandboxes.size();
        if (! juce::isPositiveAndBelow (fromIndex, n)
            || ! juce::isPositiveAndBelow (toIndex, n)
            || fromIndex == toIndex) return;
        std::swap (state.sandboxes[(size_t) fromIndex],
                   state.sandboxes[(size_t) toIndex]);
        std::swap (state.sandboxDescriptions[(size_t) fromIndex],
                   state.sandboxDescriptions[(size_t) toIndex]);
        const bool fromBypassed = state.sandboxBypassed[(size_t) fromIndex];
        state.sandboxBypassed[(size_t) fromIndex] =
            state.sandboxBypassed[(size_t) toIndex];
        state.sandboxBypassed[(size_t) toIndex] = fromBypassed;
        return;
    }
    const int n = state.pluginNodes.size();
    if (! juce::isPositiveAndBelow (fromIndex, n) || ! juce::isPositiveAndBelow (toIndex, n)
        || fromIndex == toIndex)
        return;
    state.structure.fetch_add (1, std::memory_order_release);
    state.pluginNodes.move (fromIndex, toIndex);
    rebuildChainConnections (state);   // order in the array IS the signal order
    state.graph.prepareToPlay (currentSampleRate, currentBlockSize);
    sizeDryDelay (state);
}

void HostGraph::setChainPluginBypassed (Chain chain, int index, bool bypassed)
{
    auto& state = stateFor (chain);
    const juce::ScopedLock lockEdit (state.editLock);   // edits: editLock, then graphLock
    const juce::ScopedLock lock (state.graphLock);
    if (! state.sandboxes.empty())
    {
        if (juce::isPositiveAndBelow (index, (int) state.sandboxBypassed.size()))
            state.sandboxBypassed[(size_t) index] = bypassed;
        return;
    }
    if (! juce::isPositiveAndBelow (index, state.pluginNodes.size())) return;
    // The insert's bypass tap: an atomic flag, so nothing is rebuilt or reallocated
    // while audio runs (the tap exists from the last rebuild). The insert keeps its
    // latency through bypass, whatever the plug-in's own bypass does.
    const auto& node = state.pluginNodes.getReference (index);
    if (node == nullptr) return;
    if (const auto it = state.taps.find (node->nodeID.uid); it != state.taps.end() && it->second != nullptr)
        if (auto* tap = dynamic_cast<BypassTap*> (it->second->getProcessor()))
            tap->setBypassed (bypassed);
}

bool HostGraph::isChainPluginBypassed (Chain chain, int index) const
{
    const auto& state = stateFor (chain);
    const juce::ScopedLock lock (state.editLock);   // never the graph lock: a reader must not make the audio thread miss
    if (! state.sandboxes.empty())
        return juce::isPositiveAndBelow (index, (int) state.sandboxBypassed.size())
            && state.sandboxBypassed[(size_t) index];
    if (! juce::isPositiveAndBelow (index, state.pluginNodes.size())) return false;
    return insertBypassed (state, state.pluginNodes.getReference (index));
}

void HostGraph::setChainBypassed (Chain chain, bool bypassed) noexcept
{
    stateFor (chain).chainBypassed.store (bypassed, std::memory_order_release);
}

bool HostGraph::isChainBypassed (Chain chain) const noexcept
{
    return stateFor (chain).chainBypassed.load (std::memory_order_acquire);
}

void HostGraph::setChainMix (Chain chain, float mix) noexcept
{
    stateFor (chain).chainMix.store (juce::jlimit (0.0f, 1.0f, mix),
                                     std::memory_order_release);
}

float HostGraph::getChainMix (Chain chain) const noexcept
{
    return stateFor (chain).chainMix.load (std::memory_order_acquire);
}

std::uint64_t HostGraph::stableParameterId (juce::AudioProcessorParameter& parameter,
                                            int fallbackParameterIndex)
{
    juce::String identity;
    if (auto* withId = dynamic_cast<juce::AudioProcessorParameterWithID*> (&parameter))
        identity = "id:" + withId->paramID;
    if (identity.isEmpty())
        identity = "fallback:" + juce::String (fallbackParameterIndex)
                 + ":" + parameter.getName (256);
    return (std::uint64_t) identity.hashCode64();
}

std::vector<HostGraph::ParameterSnapshot> HostGraph::getParameterSnapshots() const
{
    std::vector<ParameterSnapshot> result;
    for (int chainIndex = 0; chainIndex < (int) Chain::count; ++chainIndex)
    {
        const auto chain = (Chain) chainIndex;
        const auto& state = stateFor (chain);
        const juce::ScopedTryLock lock (state.graphLock);
        if (! lock.isLocked())
            continue;
        for (int insert = 0; insert < state.pluginNodes.size(); ++insert)
        {
            auto* processor = state.pluginNodes[insert] != nullptr
                                ? state.pluginNodes[insert]->getProcessor() : nullptr;
            if (processor == nullptr)
                continue;
            const auto& parameters = processor->getParameters();
            for (int parameterIndex = 0; parameterIndex < parameters.size(); ++parameterIndex)
            {
                auto* parameter = parameters[parameterIndex];
                if (parameter == nullptr)
                    continue;
                result.push_back ({
                    chainIndex, insert, parameterIndex,
                    stableParameterId (*parameter, parameterIndex),
                    parameter->getValue()
                });
            }
        }
    }
    return result;
}

bool HostGraph::setPluginParameterByStableId (
    Chain chain, int insertIndex, std::uint64_t wantedStableId,
    int fallbackParameterIndex, float normalizedValue)
{
    auto& state = stateFor (chain);
    const juce::ScopedLock lock (state.editLock);   // never the graph lock: a reader must not make the audio thread miss
    if (! juce::isPositiveAndBelow (insertIndex, state.pluginNodes.size()))
        return false;
    auto* processor = state.pluginNodes[insertIndex] != nullptr
                        ? state.pluginNodes[insertIndex]->getProcessor() : nullptr;
    if (processor == nullptr)
        return false;
    const auto& parameters = processor->getParameters();
    juce::AudioProcessorParameter* match = nullptr;
    for (int index = 0; index < parameters.size(); ++index)
        if (parameters[index] != nullptr
            && stableParameterId (*parameters[index], index) == wantedStableId)
        {
            match = parameters[index];
            break;
        }
    if (match == nullptr && juce::isPositiveAndBelow (
            fallbackParameterIndex, parameters.size()))
        match = parameters[fallbackParameterIndex];
    if (match == nullptr)
        return false;
    match->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, normalizedValue));
    return true;
}

void HostGraph::removeChainPlugin (Chain chain, int index)
{
    auto& state = stateFor (chain);
    const juce::ScopedLock lockEdit (state.editLock);   // edits: editLock, then graphLock
    const juce::ScopedLock lock (state.graphLock);
    if (! state.sandboxes.empty())
    {
        if (juce::isPositiveAndBelow (index, (int) state.sandboxes.size()))
        {
            state.sandboxes[(size_t) index]->stop();
            state.sandboxes.erase (state.sandboxes.begin() + index);
            state.sandboxDescriptions.erase (
                state.sandboxDescriptions.begin() + index);
            state.sandboxBypassed.erase (state.sandboxBypassed.begin() + index);
            state.structure.fetch_add (1, std::memory_order_release);
            state.pluginCountAtomic.store ((int) state.sandboxes.size(),
                                           std::memory_order_release);
        }
        return;
    }
    if (! juce::isPositiveAndBelow (index, state.pluginNodes.size())) return;
    state.builtInFactories.erase (state.pluginNodes[index]->nodeID.uid);
    state.graph.removeNode (state.pluginNodes[index]->nodeID);
    state.pluginNodes.remove (index);
    state.structure.fetch_add (1, std::memory_order_release);
    state.pluginCountAtomic.store (state.pluginNodes.size(), std::memory_order_relaxed);
    rebuildChainConnections (state);
    state.graph.prepareToPlay (currentSampleRate, currentBlockSize);
    sizeDryDelay (state);
}

// ── Stem prints ──────────────────────────────────────────────────────────────
juce::String HostGraph::PrintChain::identity() const
{
    juce::StringArray names;
    for (const auto& insert : inserts)
        names.add ((insert.sandboxed ? "isolated:" : "") + insert.name + "|" + insert.description.fileOrIdentifier);
    return names.joinIntoString ("\n");
}

HostGraph::PrintChain HostGraph::capturePrintChain (Chain chain) const
{
    PrintChain out;
    const auto& state = stateFor (chain);
    const juce::ScopedLock lock (state.graphLock);
    out.mix = state.chainMix.load (std::memory_order_relaxed);
    out.bypassed = state.chainBypassed.load (std::memory_order_relaxed);
    for (const auto& node : state.pluginNodes)
    {
        auto* processor = node != nullptr ? node->getProcessor() : nullptr;
        if (processor == nullptr) continue;
        PrintInsert insert;
        insert.name = processor->getName();
        insert.bypassed = insertBypassed (state, node);
        if (auto* instance = dynamic_cast<juce::AudioPluginInstance*> (processor))
            instance->fillInPluginDescription (insert.description);
        if (const auto it = state.builtInFactories.find (node->nodeID.uid); it != state.builtInFactories.end())
            insert.builtIn = it->second;
        processor->getStateInformation (insert.state);
        insert.latency = processor->getLatencySamples();
        out.inserts.push_back (std::move (insert));
    }
    for (size_t i = 0; i < state.sandboxes.size(); ++i)
    {
        PrintInsert insert;
        insert.description = state.sandboxDescriptions[i];
        insert.name = insert.description.name;
        insert.sandboxed = true;
        insert.bypassed = i < state.sandboxBypassed.size() && state.sandboxBypassed[i];
        insert.state = state.sandboxes[i]->getStateSnapshot();
        out.inserts.push_back (std::move (insert));
    }
    return out;
}

std::unique_ptr<juce::AudioProcessor> HostGraph::createPrintInstance (const PrintInsert& insert, double sampleRate,
                                                                      int blockSize, juce::String& error)
{
    std::unique_ptr<juce::AudioProcessor> instance;
    if (insert.sandboxed)
    {
        // The helper's audio ring is real-time only: a late block comes back dry.
        // Printing through it would not be repeatable, so it is not attempted.
        error = "it runs in a separate helper, which cannot print yet";
        return {};
    }
    if (insert.builtIn)
        instance = insert.builtIn();
    else if (isPluginQuarantined (insert.description))
    {
        error = "it crashed while loading before";
        return {};
    }
    else
    {
        // Opening a plug-in runs its code: arm the same dead man's pedal as a load.
        const auto pedal = getLoadDeadMansPedalFile();
        pedal.replaceWithText (insert.description.fileOrIdentifier);
        juce::String why;
        instance = formatManager.createPluginInstance (insert.description, sampleRate, blockSize, why);
        if (instance != nullptr && insert.state.getSize() > 0)
            instance->setStateInformation (insert.state.getData(), (int) insert.state.getSize());
        pedal.deleteFile();
        if (instance == nullptr) error = why.isNotEmpty() ? why : juce::String ("it could not be opened");
        return instance;
    }
    if (instance == nullptr) { error = "it could not be opened"; return {}; }
    if (insert.state.getSize() > 0)
        instance->setStateInformation (insert.state.getData(), (int) insert.state.getSize());
    return instance;
}

bool HostGraph::addBuiltInProcessor (Chain chain, ProcessorFactory factory)
{
    if (! factory) return false;
    auto processor = factory();
    if (processor == nullptr) return false;
    auto& state = stateFor (chain);
    {
        const juce::ScopedLock lockEdit (state.editLock);   // edits: editLock, then graphLock
        const juce::ScopedLock lock (state.graphLock);
        if (! state.sandboxes.empty()) return false;
    }
    if (! state.prepared) initialiseGraph (state);
    const juce::ScopedLock lockEdit (state.editLock);   // edits: editLock, then graphLock
    const juce::ScopedLock lock (state.graphLock);
    auto node = state.graph.addNode (std::move (processor));
    if (node == nullptr) return false;
    state.builtInFactories[node->nodeID.uid] = std::move (factory);
    state.pluginNodes.add (node);
    state.structure.fetch_add (1, std::memory_order_release);
    state.pluginCountAtomic.store (state.pluginNodes.size(), std::memory_order_relaxed);
    rebuildChainConnections (state);
    state.graph.setPlayConfigDetails (currentChannels, currentChannels, currentSampleRate, currentBlockSize);
    state.graph.prepareToPlay (currentSampleRate, currentBlockSize);
    sizeDryDelay (state);
    state.prepared = true;
    return true;
}
