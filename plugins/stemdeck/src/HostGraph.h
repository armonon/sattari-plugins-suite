#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <thread>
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
    // Blocks of this chain that missed the chain lock since it was created. Each one
    // plays the dry signal for that block, so a print of a take with a miss differs
    // from what was heard there.
    // Message thread. A plug-in may change its latency after it was wired in (one whose
    // latency follows a setting reports it when it next runs), and the graph sums
    // latencies only when rebuilt. Rebuilds any chain whose inserts no longer add up to
    // its latency; returns true when one did, so the caller re-publishes compensation.
    bool followLatencyChanges();
    int getChainLockMisses (Chain chain) const noexcept { return stateFor (chain).lockMisses.load (std::memory_order_relaxed); }

    // ── Insert moves stamped where they are heard ────────────────────────────────
    // A parameter or bypass move on a hosted insert used to be set from the message
    // thread, so a block already rendering could pick it up before its stamp. Now the
    // message thread resolves the move (resolveInsertMove, under the lock), the audio
    // thread hands it to the chain at the start of the block that plays it
    // (queueInsertMove, no lock), and processChain applies it under the lock it already
    // holds, before the inserts run. A move whose layout changed in between is dropped
    // and counted (the insert it named is gone or moved); one that waits through a
    // missed lock is applied a block late and counted.
    struct InsertMove
    {
        enum class Kind : std::uint8_t { parameter, bypass };
        Kind kind = Kind::parameter;
        int insert = -1;
        int parameter = -1;          // resolved index into getParameters()
        float value = 0.0f;
        std::uint32_t structure = 0; // the chain's layout when it was resolved
    };
    static constexpr int kMaxPendingInsertMoves = 64;
    // Message thread. False when the chain cannot take it this way (sandboxed, no such
    // insert or parameter): apply it the old way then.
    bool resolveInsertMove (Chain chain, InsertMove& move, std::uint64_t stableParameterId, int fallbackParameterIndex) const;
    // Audio thread, block start. False when the chain's queue is full (counted).
    bool queueInsertMove (Chain chain, const InsertMove& move) noexcept;
    int getInsertMovesDropped (Chain chain) const noexcept { return stateFor (chain).movesDropped.load (std::memory_order_relaxed); }
    int getInsertMovesLate (Chain chain) const noexcept { return stateFor (chain).movesLate.load (std::memory_order_relaxed); }
    // Tests only: hold this from another thread to make processChain miss its lock.
    juce::CriticalSection& chainLockForTesting (Chain chain) noexcept { return stateFor (chain).graphLock; }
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
    // Bypass for one insert, done by the chain rather than by the plug-in. A tap sits
    // after every insert. Its first `channels` inputs are the insert's output, the
    // rest are the insert's own input. AudioProcessorGraph delays that second path by
    // the insert's latency to line the two up, so bypass picks an input that is
    // already on the same grid. A plug-in that reports latency but does not delay
    // in its own bypass (JUCE's default processBlockBypassed) cannot shift its stem,
    // the insert keeps running so it does not jump when turned back on, and toggling
    // is an atomic flag: nothing is rebuilt. A switch is a linear blend over one block.
    class BypassTap final : public juce::AudioProcessor
    {
    public:
        explicit BypassTap (int numChannels)
            : AudioProcessor (BusesProperties()
                  .withInput ("In", juce::AudioChannelSet::discreteChannels (2 * juce::jmax (1, numChannels)))
                  .withOutput ("Out", juce::AudioChannelSet::discreteChannels (juce::jmax (1, numChannels)))),
              channels (juce::jmax (1, numChannels)) {}
        void setBypassed (bool b) noexcept { bypassed.store (b, std::memory_order_release); }
        bool isBypassed() const noexcept { return bypassed.load (std::memory_order_acquire); }
        int getChannels() const noexcept { return channels; }
        const juce::String getName() const override { return "Insert bypass"; }
        void prepareToPlay (double, int) override { smoothed = isBypassed() ? 1.0f : 0.0f; }
        void releaseResources() override {}
        bool isBusesLayoutSupported (const BusesLayout&) const override { return true; }
        void processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer&) override
        {
            const float target = isBypassed() ? 1.0f : 0.0f, from = smoothed;
            const int n = audio.getNumSamples();
            if (audio.getNumChannels() >= 2 * channels && (from > 0.0f || target > 0.0f))
                for (int c = 0; c < channels; ++c)
                {
                    auto* out = audio.getWritePointer (c);
                    const auto* dry = audio.getReadPointer (channels + c);
                    if (from >= 1.0f && target >= 1.0f) { juce::FloatVectorOperations::copy (out, dry, n); continue; }
                    for (int i = 0; i < n; ++i)
                    {
                        const float m = from + (target - from) * (float) (i + 1) / (float) n;
                        out[i] = out[i] * (1.0f - m) + dry[i] * m;
                    }
                }
            smoothed = target;
        }
        double getTailLengthSeconds() const override { return 0.0; }
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}
    private:
        const int channels;
        std::atomic<bool> bypassed { false };
        float smoothed = 0.0f;   // audio thread
    };

    // input -> insert -> tap -> insert -> tap ... -> output, the insert's input also
    // feeding its tap. Used by the live chains and by the stem print's copy.
    static void wireChain (juce::AudioProcessorGraph& graph,
                           const juce::AudioProcessorGraph::Node::Ptr& input,
                           const std::vector<juce::AudioProcessorGraph::Node::Ptr>& inserts,
                           const std::vector<juce::AudioProcessorGraph::Node::Ptr>& taps,
                           const juce::AudioProcessorGraph::Node::Ptr& output,
                           int channels)
    {
        for (const auto& c : graph.getConnections()) graph.removeConnection (c);
        if (input == nullptr || output == nullptr) return;
        auto previous = input;
        for (size_t i = 0; i < inserts.size(); ++i)
        {
            const auto& insert = inserts[i];
            if (insert == nullptr) continue;
            const auto tap = i < taps.size() ? taps[i] : nullptr;
            for (int ch = 0; ch < channels; ++ch)
            {
                graph.addConnection ({ { previous->nodeID, ch }, { insert->nodeID, ch } });
                if (tap != nullptr)
                {
                    graph.addConnection ({ { insert->nodeID, ch }, { tap->nodeID, ch } });
                    graph.addConnection ({ { previous->nodeID, ch }, { tap->nodeID, channels + ch } });
                }
            }
            previous = tap != nullptr ? tap : insert;
        }
        for (int ch = 0; ch < channels; ++ch)
            graph.addConnection ({ { previous->nodeID, ch }, { output->nodeID, ch } });
    }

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

        // The audio thread also uses the line WITHOUT the chain lock, when it misses
        // that lock (processUnlocked). So a resize first takes the line away
        // (ready = false) and waits for the audio thread to leave it (busy). Only the
        // message thread ever waits, and only for the rest of one block.
        std::atomic<bool> ready { false }, busy { false };

        // Message thread. Never shrinks.
        void reserve (int channels, int latencySamples, int blockSize)
        {
            const int needed = juce::jmax (kMinimumCapacity,
                                           juce::nextPowerOfTwo (latencySamples + blockSize + 1));
            if (line.getNumChannels() >= channels && line.getNumSamples() >= needed)
            {
                ready.store (true);
                return;
            }
            ready.store (false);
            while (busy.load()) std::this_thread::yield();
            line.setSize (juce::jmax (channels, line.getNumChannels()),
                          juce::jmax (needed, line.getNumSamples()), false, true, false);
            write = 0;
            ready.store (true);
        }
        // Audio thread, without the chain lock. False if the line was being resized.
        bool processUnlocked (juce::AudioBuffer<float>& dry, int channels, int n, int latency) noexcept
        {
            busy.store (true);
            const bool usable = ready.load();
            if (usable) process (dry, channels, n, latency);
            busy.store (false);
            return usable;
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
        int latency = -1;                        // what it reported at take start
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
        // Held, before graphLock, by everything that changes this chain's structure
        // (nodes, taps, sandboxes, connections), always off the audio thread. Readers
        // on the message thread (resolving an insert move, setting a parameter, latency,
        // bypass and name queries) take this one alone, so they never hold graphLock
        // while the audio thread try-locks it: before, a knob move during a take could
        // make a block miss its chain (played dry; seen in StemDeckExactCapture).
        mutable juce::CriticalSection editLock;
        bool prepared = false;   // graph built (I/O nodes exist); plugins may be loaded
        bool live = false;       // prepareToPlay done — safe for processChain
        // Mirrors pluginNodes.size() for a lock-free "is this chain empty?" check on
        // the audio thread. Written on the message thread under graphLock.
        std::atomic<int> pluginCountAtomic { 0 };
        // Preallocated dry safety copy. A plugin that emits NaN/Inf or runaway
        // amplitude is automatically bypassed for the rest of the session.
        juce::AudioBuffer<float> safetyBuffer;
        DryDelay dryDelay;   // sized under graphLock on the message thread
        int lastLatency = 0;  // audio thread: the latency of the last locked block
        std::atomic<bool> outputFaulted { false };
        std::atomic<bool> chainBypassed { false };
        std::atomic<float> chainMix { 1.0f };
        float smoothedChainMix = 1.0f;   // audio thread only
        // Audio-thread-only topology handoff smoothing. A concurrent graph edit is
        // never waited on; the dry fallback and the first wet block are feathered
        // over 64 samples so a lock miss cannot become a full-scale click.
        std::array<float, 16> lastOutputSample {};
        bool resumeFromDry = false;
        // After a missed block the inserts' first `latency` samples are from before the
        // gap, so the delayed dry signal plays until then. Counts up from -latency.
        int sinceResume = 0;   // audio thread
        std::atomic<int> lockMisses { 0 };
        // Bumped under graphLock whenever the inserts change (added, removed, moved,
        // rebuilt), so a move resolved against one layout is never applied to another.
        std::atomic<std::uint32_t> structure { 0 };
        std::atomic<int> movesDropped { 0 }, movesLate { 0 };
        // Insert moves handed over by the audio thread at block start, applied by
        // processChain once it holds the lock, before the chain plays. Audio thread only.
        std::array<InsertMove, kMaxPendingInsertMoves> pendingMoves {};
        int pendingMoveCount = 0;
        // One helper per untrusted insert: a crash only removes that effect and
        // never takes the host or its sibling inserts with it.
        std::vector<std::unique_ptr<PluginSandboxClient>> sandboxes;
        std::vector<juce::PluginDescription> sandboxDescriptions;
        std::vector<bool> sandboxBypassed; // guarded by graphLock
        // Built-in processors by node, so a stem print can make its own copy.
        std::map<juce::uint32, ProcessorFactory> builtInFactories; // guarded by graphLock
        // The bypass tap after each insert, by the insert's node uid. Guarded by graphLock.
        std::map<juce::uint32, juce::AudioProcessorGraph::Node::Ptr> taps;
    };

    juce::AudioPluginFormat* findFormatByName (const juce::String& formatName) const;
    ChainState& stateFor (Chain chain);
    const ChainState& stateFor (Chain chain) const;
    void initialiseGraph (ChainState& state);
    void rebuildChainConnections (ChainState& state);   // input -> plugins... -> output
    void sizeDryDelay (ChainState& state);              // under graphLock, message thread
    juce::AudioProcessorGraph::Node::Ptr tapFor (ChainState& state, const juce::AudioProcessorGraph::Node::Ptr& insert);
    static bool insertBypassed (const ChainState& state, const juce::AudioProcessorGraph::Node::Ptr& insert);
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
