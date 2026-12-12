#pragma once

#include <JuceHeader.h>
#include <array>
#include <functional>
#include <map>
#include <vector>
#include "PluginSandboxClient.h"

// Standalone-first plugin host graph. The graph is intentionally separate from
// DeckPlayer so plugin scanning/instantiation can happen off the audio path and
// processBlock only sees already-prepared AudioProcessorGraph chains.
class HostGraph
{
public:
    enum class Chain
    {
        deckA = 0,
        deckB,
        deckC,
        deckD,
        mic,
        master,
        // 16 per-stem chains (4 decks x 4 stems), deck-major. Appended AFTER master so
        // the six original ids keep their numeric values — chainId() strings are
        // persisted in saved state, and renumbering would silently reassign a user's
        // FX to a different chain on load.
        stemFirst,
        // Appended after the original persisted chain ids and the 16 stem chains.
        // These give dynamic channel slots E-H real insert racks without renumbering
        // any existing session's chain.
        channelExtraFirst = stemFirst + 16,
        count = channelExtraFirst + 4
    };

    static constexpr int kNumDecks       = 4;
    static constexpr int kNumChannelChains = 8;
    static constexpr int kNumStemsPerDeck = 4;   // drums, bass, music, vocals

    // stemIndex is 0..3 (drums, bass, music, vocals) — i.e. DeckPlayer::drumsStem - 1.
    static constexpr Chain stemChain (int deckIndex, int stemIndex) noexcept
    {
        return (Chain) ((int) Chain::stemFirst + deckIndex * kNumStemsPerDeck + stemIndex);
    }
    static constexpr bool isStemChain (Chain c) noexcept
    {
        return (int) c >= (int) Chain::stemFirst
            && (int) c < (int) Chain::channelExtraFirst;
    }
    static constexpr Chain channelChain (int slot) noexcept
    {
        return slot < kNumDecks
                   ? (Chain) slot
                   : (Chain) ((int) Chain::channelExtraFirst
                              + slot - kNumDecks);
    }
    static constexpr bool isChannelChain (Chain c) noexcept
    {
        return ((int) c >= 0 && (int) c < kNumDecks)
            || ((int) c >= (int) Chain::channelExtraFirst
                && (int) c < (int) Chain::count);
    }

    struct ScanResult
    {
        juce::StringArray scannedFormats;
        juce::Array<juce::PluginDescription> plugins;
        juce::StringArray blacklistedFiles;
        juce::StringArray messages;
    };

    using LoadCallback = std::function<void(bool success, juce::String message)>;

    HostGraph();
    ~HostGraph();

    void prepare (double sampleRate, int blockSize, int channels);
    void release();
    void processChain (Chain chain, juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi);
    // Stage-safe global bypass. The rack state stays intact, but every hosted
    // insert becomes a zero-cost dry pass until the performer clears SAFE mode.
    void setEmergencyBypass (bool bypass) noexcept
    {
        emergencyBypass.store (bypass, std::memory_order_release);
    }
    bool isEmergencyBypassed() const noexcept
    {
        return emergencyBypass.load (std::memory_order_acquire);
    }

    juce::StringArray getSupportedPluginFormats() const;
    juce::String getStatusSummary() const;
    // Message-thread health telemetry for rehearsal and automatic continuity.
    // Includes both in-process safety bypasses and crashed helper processes.
    int getFaultedChainCount() const;
    juce::Array<juce::PluginDescription> getKnownPlugins() const;
    juce::File getCacheFile() const;

    // Third-party discovery runs in the out-of-process helper. Trusted Sattari
    // effects may still use the in-process graph for full editor/automation access.
    ScanResult scanDefaultLocations (int maxPluginsPerFormat = 64, bool recursive = true);
    // Scan ONLY the trusted Sattari suite.
    ScanResult scanSattariOnly();
    bool loadCache();
    bool saveCache() const;
    juce::ValueTree createState() const;
    juce::StringArray restoreState (const juce::ValueTree&);

    void loadPluginToChainAsync (Chain chain,
                                 const juce::PluginDescription& description,
                                 LoadCallback callback);
    void clearChain (Chain chain);

    // Rack introspection (message thread): list loaded plugins + reach their editors.
    int getChainPluginCount (Chain chain) const;
    // Latency this chain's loaded plugins introduce, in samples. Drives plugin delay
    // compensation so channels with FX stay phase-aligned with those without (§3.3).
    int getChainLatencySamples (Chain chain) const;
    juce::String getChainPluginName (Chain chain, int index) const;
    juce::AudioProcessor* getChainPluginProcessor (Chain chain, int index) const;
    void removeChainPlugin (Chain chain, int index);
    // Reorder and bypass: pluginNodes is an ordered array that rebuildChainConnections
    // wires input->[0]->[1]->...->output, so moving an entry IS reordering the chain.
    void moveChainPlugin (Chain chain, int fromIndex, int toIndex);
    void setChainPluginBypassed (Chain chain, int index, bool bypassed);
    bool isChainPluginBypassed (Chain chain, int index) const;
    void setChainBypassed (Chain chain, bool bypassed) noexcept;
    bool isChainBypassed (Chain chain) const noexcept;
    void setChainMix (Chain chain, float mix) noexcept;
    float getChainMix (Chain chain) const noexcept;

    struct ParameterSnapshot
    {
        int chainIndex = 0;
        int insertIndex = 0;
        int fallbackParameterIndex = 0;
        std::uint64_t stableParameterId = 0;
        float normalizedValue = 0.0f;
    };
    // Message-thread polling bridge for native hosted-plugin editors. Parameter
    // callbacks may run on the audio thread, so capture observes normalized values
    // here instead of taking locks or allocating in AudioProcessorParameter::Listener.
    std::vector<ParameterSnapshot> getParameterSnapshots() const;
    bool setPluginParameterByStableId (Chain chain, int insertIndex,
                                       std::uint64_t stableParameterId,
                                       int fallbackParameterIndex,
                                       float normalizedValue);

    // ── Stem prints (StemPrint.h) ─────────────────────────────────────────────
    // The dry side of a chain, delayed by the chain's latency. Used by processChain
    // and by the stem print's copy of a chain, so the two cannot drift apart.
    // The dry signal must be delayed for two reasons. With chain mix below 1, the
    // dry and wet halves would otherwise sit `latency` samples apart and comb filter.
    // And a bypassed chain still reports its latency to the stem compensation, so
    // it must still delay by it, or the stem lands early against the others.
    // Sized on the message thread; process() never allocates.
    struct DryDelay
    {
        static constexpr int kMinimumCapacity = 16384;
        juce::AudioBuffer<float> line;
        int write = 0;

        // Message thread. Never shrinks, so a buffer in use stays valid in size.
        void reserve (int channels, int latencySamples, int blockSize)
        {
            const int needed = juce::jmax (kMinimumCapacity,
                                           juce::nextPowerOfTwo (latencySamples + blockSize + 1));
            if (line.getNumChannels() >= channels && line.getNumSamples() >= needed) return;
            line.setSize (juce::jmax (channels, line.getNumChannels()),
                          juce::jmax (needed, line.getNumSamples()), false, true, false);
            write = 0;
        }
        int capacity() const noexcept { return line.getNumSamples(); }
        // Replaces the first n samples of `dry` with the same signal `latency`
        // samples earlier. Latency above the capacity is clamped.
        void process (juce::AudioBuffer<float>& dry, int channels, int n, int latency) noexcept
        {
            const int size = capacity();
            if (size <= 0 || n <= 0) return;
            channels = juce::jmin (channels, line.getNumChannels(), dry.getNumChannels());
            latency = juce::jlimit (0, size - 1, latency);
            for (int c = 0; c < channels; ++c)
            {
                auto* store = line.getWritePointer (c);
                auto* io = dry.getWritePointer (c);
                int w = write;
                for (int i = 0; i < n; ++i)
                {
                    store[w] = io[i];
                    int r = w - latency;
                    if (r < 0) r += size;
                    io[i] = store[r];
                    if (++w == size) w = 0;
                }
            }
            write = (write + n) % size;
        }
    };

    // A print renders a stem offline after the take, through its OWN copy of the
    // stem's chain. These describe the chain as it stood when the take began, so the
    // copy starts where the live one did. Message thread only.
    using ProcessorFactory = std::function<std::unique_ptr<juce::AudioProcessor>()>;
    struct PrintInsert
    {
        juce::String name;
        juce::PluginDescription description;
        juce::MemoryBlock state;                 // getStateInformation at take start
        bool bypassed = false;
        bool sandboxed = false;                  // lives in a helper process
        ProcessorFactory builtIn;                // set for a built-in processor
    };
    struct PrintChain
    {
        std::vector<PrintInsert> inserts;
        float mix = 1.0f;
        bool bypassed = false;
        // Names in order: a different list at the end of a take means the chain was
        // edited mid-take, which a print cannot replay.
        juce::String identity() const;
    };
    PrintChain capturePrintChain (Chain) const;
    // A fresh, unprepared instance with the take-start state restored. Null, with a
    // reason, when it cannot be had (sandboxed, quarantined, failed to open).
    std::unique_ptr<juce::AudioProcessor> createPrintInstance (const PrintInsert&, double sampleRate,
                                                               int blockSize, juce::String& error);
    // Hosts a processor built in to the app (no plug-in file) at the end of a chain.
    // The factory is kept so a print can make its own copy. Message thread.
    bool addBuiltInProcessor (Chain, ProcessorFactory);

    static juce::String chainId (Chain chain);
    static juce::String chainName (Chain chain);
    static std::uint64_t stableParameterId (juce::AudioProcessorParameter&,
                                            int fallbackParameterIndex);

private:
    struct ChainState
    {
        juce::AudioProcessorGraph graph;
        juce::AudioProcessorGraph::Node::Ptr inputNode;
        juce::AudioProcessorGraph::Node::Ptr outputNode;
        juce::Array<juce::AudioProcessorGraph::Node::Ptr> pluginNodes;
        mutable juce::CriticalSection graphLock;
        bool prepared = false;   // graph built (I/O nodes exist); plugins may be loaded
        bool live = false;       // prepareToPlay done — safe for processChain
        // Mirrors pluginNodes.size() for a lock-free "is this chain empty?" check on
        // the audio thread. Written on the message thread under graphLock.
        std::atomic<int> pluginCountAtomic { 0 };
        // Preallocated dry safety copy. A plugin that emits NaN/Inf or runaway
        // amplitude is automatically bypassed for the rest of the session.
        juce::AudioBuffer<float> safetyBuffer;
        DryDelay dryDelay;   // sized under graphLock on the message thread
        std::atomic<bool> outputFaulted { false };
        std::atomic<bool> chainBypassed { false };
        std::atomic<float> chainMix { 1.0f };
        float smoothedChainMix = 1.0f;   // audio thread only
        // Audio-thread-only topology handoff smoothing. A concurrent graph edit is
        // never waited on; the dry fallback and the first wet block are feathered
        // over 64 samples so a lock miss cannot become a full-scale click.
        std::array<float, 16> lastOutputSample {};
        bool resumeFromDry = false;
        // One helper per untrusted insert: a crash only removes that effect and
        // never takes the host or its sibling inserts with it.
        std::vector<std::unique_ptr<PluginSandboxClient>> sandboxes;
        std::vector<juce::PluginDescription> sandboxDescriptions;
        std::vector<bool> sandboxBypassed; // guarded by graphLock
        // Built-in processors by node, so a stem print can make its own copy.
        std::map<juce::uint32, ProcessorFactory> builtInFactories; // guarded by graphLock
    };

    juce::AudioPluginFormat* findFormatByName (const juce::String& formatName) const;
    ChainState& stateFor (Chain chain);
    const ChainState& stateFor (Chain chain) const;
    void initialiseGraph (ChainState& state);
    void rebuildChainConnections (ChainState& state);   // input -> plugins... -> output
    void sizeDryDelay (ChainState& state);              // under graphLock, message thread
    static int chainLatencyLocked (const ChainState& state);
    bool standaloneHostingEnabled() const noexcept;
    juce::File getLoadDeadMansPedalFile() const;
    juce::File getLoadQuarantineFile() const;
    bool isPluginQuarantined (
        const juce::PluginDescription&) const;

    juce::AudioPluginFormatManager formatManager;
    juce::KnownPluginList knownPluginList;
    std::array<ChainState, (size_t) Chain::count> chains;
    double currentSampleRate = 44100.0;
    int currentBlockSize = 512;
    int currentChannels = 2;
    juce::StringArray quarantinedPluginFiles;
    std::atomic<bool> pluginLoadInFlight { false };
    std::atomic<bool> emergencyBypass { false };
    std::shared_ptr<std::atomic<bool>> aliveFlag {
        std::make_shared<std::atomic<bool>> (true) };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HostGraph)
};
