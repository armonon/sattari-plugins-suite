#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// StemPrint — four clean stems per channel from a performed take.
//
// WHY: a take's channel recording has the performer's stem kills baked in. A
// vocal switched off live is simply not in that file, so "run the vocal 16 bars
// longer" has nothing to extend. Recording four extra lanes live would fix that,
// but would push key-locked decks off their normal render path while performing.
//
// HOW: while a take records, the audio thread logs what each deck player was
// TOLD (DriveRecord: position, tempo, pitch, loop, sync lock), a few numbers on
// change, no audio. After the take a worker drives a private DeckPlayer with the
// same instructions, one stem at a time at unity, and writes one file per stem.
// Same player code, same decisions, so the timing is the performance's. Stem
// switches, trims, faders and the crossfader are NOT printed: they become block
// edges and an editable level curve.
//
// A print keeps going where the performance stopped: after a channel is stopped it
// free-runs until that channel is next played, the track ends, or the take ends.
// That is the material a block is dragged out into.
//
// The per-stem filter and send ARE printed, with the same processor that ran live.
// So are plug-ins hosted on a stem: each print gets its own copy of the stem's chain
// (HostGraph::capturePrintChain at take start, so it starts from the state the live
// one had), the insert moves of the take are replayed at the sample they were applied
// live, and the chain's latency is taken off so the print stays on the take's grid.
// A chain that cannot be copied (an insert in a helper process, one that will not
// open, or a chain edited mid-take) is printed dry and named in
// Channel::pluginsLeftOut, per stem.
//
// The event stream stays the record of intent. The drive log is derived, lives in
// memory only, and changes no saved format.
//
// Stems are in DISPLAY order in this header: 0 vocals, 1 drums, 2 bass, 3 other.
// ─────────────────────────────────────────────────────────────────────────────

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <vector>
#include "DeckPlayer.h"
#include "HostGraph.h"
#include "TempoTimeMap.h"

namespace stemdeck::stemprint
{
inline constexpr int kStems = 4;
inline constexpr std::array<int, kStems> kPlayerLane {{ DeckPlayer::vocalsStem, DeckPlayer::drumsStem,
                                                        DeckPlayer::bassStem, DeckPlayer::musicStem }};

using Curve = std::vector<std::pair<double, float>>;   // seconds, linear gain

struct DriveRecord
{
    juce::int64 sample = 0;
    std::uint32_t track = 0;              // DeckPlayer::LoadedAudio::identity of the full mix
    bool play = false, keepPitch = false, synced = false, loopOn = false, slip = false;
    bool original = false;                // Original mix audition: every stem at unity
    bool directStems = false;             // separated stems played beside the mix, not a live split
    bool stemPlugins = false;             // a hosted plug-in sat on a stem
    bool continued = false;               // re-drive only: a tempo step inside a block, not a new instruction
    float tempo = 1.0f, pitch = 1.0f, rate = 1.0f;
    double position = 0.0;                // reference samples: playhead before this block
    double seek = -1.0;                   // consumed in this block; -1 = none
    double locked = 0.0, lockedRate = 0.0, syncOffset = 0.0;
    double loopIn = -1.0, loopOut = -1.0;
    std::array<float, DeckPlayer::numStemLanes> stemPitch {};
    std::array<float, DeckPlayer::numStemLanes> stemGain {{ 1, 1, 1, 1, 1 }};
    std::array<float, DeckPlayer::numStemLanes> stemFilter {{ 0.5f, 0.5f, 0.5f, 0.5f, 0.5f }};
    std::array<float, DeckPlayer::numStemLanes> stemSend {};
    float trim = 1.0f;                    // linear
    float level = 1.0f;                   // fader x mute/solo x crossfader
    float send = 1.0f;                    // the mute/solo x crossfader part of `level` (rolling capture; not saved)
    float stemLevel (int displayStem) const noexcept;
};

// A change to a stem's hosted chain during a take, as applied live (an insertParam,
// insertBypass, chainMix or chainBypass event).
struct InsertMove
{
    enum class Kind { parameter, insertBypass, chainMix, chainBypass };
    juce::int64 sample = 0;               // take sample the live chain took it at
    Kind kind = Kind::parameter;
    int insert = 0, fallbackParameter = 0;
    std::uint64_t stableId = 0;
    float value = 0.0f;
};
// Display stem (0 vocals .. 3 other) -> HostGraph's per-deck stem index.
inline constexpr int hostStemIndex (int displayStem) noexcept
{ return kPlayerLane[(size_t) displayStem] - DeckPlayer::drumsStem; }

// Audio thread in, message thread out. One producer, one consumer per deck.
class DriveLog
{
public:
    static constexpr int kDecks = 8;
    void begin (double sampleRate);                                  // callback boundary held
    void note (int deck, DriveRecord, int numSamples, const DeckPlayer::LoadedAudio* track) noexcept;
    void drain();                                                    // any one non-audio thread
    // Message thread. The chain on each stem as the take began, and what changed it.
    void noteChainAtStart (int deck, int displayStem, HostGraph::PrintChain);
    void noteInsert (int deck, int displayStem, InsertMove);
    // Message thread, at take start: the stem tier (MainPluginProcessor::StemTier) the
    // channel plays and the song it plays it for. Neural windows are held to the take's end.
    void noteStemTier (int deck, int tier, const juce::String& path);
    bool isLogging() const noexcept { return logging.load (std::memory_order_acquire); }
    struct StemChain
    {
        HostGraph::PrintChain atStart;
        std::vector<InsertMove> moves;
    };
    struct Take
    {
        std::array<std::vector<DriveRecord>, kDecks> decks;
        std::map<std::uint32_t, juce::String> tracks;                // identity -> path
        std::array<std::array<StemChain, kStems>, kDecks> chains;
        std::array<int, kDecks> tierAtStart { -1, -1, -1, -1, -1, -1, -1, -1 };
        std::array<juce::String, kDecks> tierPath;                   // the song tierAtStart is for
        bool complete = true;                                        // false: the log overflowed
    };
    Take finish();

    // Rolling capture (no take running): a second log that never ends. Every channel
    // writes a full record in the block a mark lands on, so a window can start there as
    // a take starts at its first block. Marks are asked for on the message thread and
    // taken by the next block.
    void requestMark() noexcept { marked.store (-1); markWanted.store (true, std::memory_order_release); }
    juce::int64 markedAt() const noexcept { return marked.load (std::memory_order_acquire); }   // -1: not yet
    void beginBlock (juce::int64 sample) noexcept                    // audio thread, before the block's notes
    {
        marking = markWanted.exchange (false, std::memory_order_acq_rel);
        if (marking) marked.store (sample, std::memory_order_release);
    }
    bool hasOverflowed() const noexcept { return overflowed.load(); }
    void dropBefore (juce::int64 sample);                            // message thread, after drain()
    Take window (juce::int64 from, juce::int64 length);              // message thread: starts on a mark; rebased to 0

private:
    std::atomic<bool> markWanted { false };
    std::atomic<juce::int64> marked { -1 };
    bool marking = false;                                            // audio thread
    static constexpr int kCapacity = 4096, kTrackNotes = 32;
    struct TrackNote { std::uint32_t id = 0; std::array<char, 2048> path {}; };
    struct Lane
    {
        std::vector<DriveRecord> ring;
        std::vector<TrackNote> notes;
        juce::AbstractFifo fifo { kCapacity }, noteFifo { kTrackNotes };
        DriveRecord base;                                            // last one emitted
        bool hasBase = false;
        double previousLocked = 0.0; int previousSamples = 0; bool previousSynced = false;
        std::uint32_t lastTrack = 0;
    };
    std::array<Lane, kDecks> lanes;
    Take collected;
    double rateHz = 48000.0;
    std::atomic<bool> overflowed { false }, logging { false };
};

// A private copy of one stem's hosted chain, wired and mixed as HostGraph does live
// (series graph, wet/dry mix, chain bypass, invalid output turns it dry for good).
class InsertChain
{
public:
    InsertChain() = default;
    ~InsertChain();
    // Message thread: the processors arrive with their take-start state restored.
    bool prepare (std::vector<std::unique_ptr<juce::AudioProcessor>>, const HostGraph::PrintChain&,
                  double sampleRate, int blockSize);
    int latencySamples() const noexcept { return latency; }
    void apply (const InsertMove&);                                  // worker
    void process (juce::AudioBuffer<float>&, int numSamples);        // worker, numSamples <= blockSize
    bool hasFaulted() const noexcept { return faulted; }
    // Whether an insert's latency had to be woken by running silence, and whether each
    // then matched what it reported live at take start.
    bool latencyWasWarmed() const noexcept { return latencyWarmed; }
    bool latencyMatchesTake() const noexcept { return latencyMatches; }
private:
    juce::AudioProcessorGraph graph;
    std::vector<juce::AudioProcessorGraph::Node::Ptr> nodes;
    std::vector<juce::AudioProcessorGraph::Node::Ptr> taps;     // one BypassTap per insert
    juce::AudioBuffer<float> dry;
    HostGraph::DryDelay dryDelay;
    juce::MidiBuffer midi;
    float mix = 1.0f, smoothedMix = 1.0f;
    bool bypassed = false, faulted = false, latencyWarmed = false, latencyMatches = true;
    int latency = 0, maxBlock = 0;
    JUCE_DECLARE_NON_COPYABLE (InsertChain)
};

// The channel a block came from, as one signal. The export plays the channel's own
// recording wherever none of its stems was edited, so the mix is stretched once, as it
// was live: stretching four stems apart and adding them loses about 0.5 dB where they
// share sound. Shared by every block of one channel in one take.
using Spans = std::vector<std::pair<double, double>>;   // take seconds, start < end, sorted
struct Redrive;
// Saved formats (docs/session-schema.md, "Stem blocks"). A reader refuses a version it
// does not know and falls back to the prints.
inline constexpr int kChannelTakeVersion = 1;   // the "channel" object in a saved stem block
inline constexpr int kRedriveVersion = 1;       // <take>-deck-X.drive.json
struct ChannelTake
{
    juce::String source;                  // the clean recording: before the fader, no stem effects
    Curve level;                          // fader x mute/solo x crossfader, take time
    Spans plain;                          // where no stem had its filter, send or a plug-in on
    std::array<Spans, kStems> performed;  // every block of each stem, as printed
    juce::String redriveFile;             // what the channel was told (saveRedrive), beside the take
    std::shared_ptr<const Redrive> redrive;   // the same, in memory, while this session runs
};
struct Region;

// One block on a stem lane: where the performance let that stem be heard.
struct Region
{
    int stem = 0;
    double start = 0.0, end = 0.0;        // take seconds (= seconds into the print)
    double head = 0.0, tail = 0.0;        // length of the performed fade in / fade out
    double from = 0.0, until = 0.0;       // the same unbroken stretch of the track: the trim limits
    juce::String label;                   // track name
    Curve curve;                          // performed level across the region
    std::shared_ptr<const ChannelTake> channel;   // null for takes printed before 2026-12-17
};
std::shared_ptr<const ChannelTake> channelTakeFor (const std::vector<DriveRecord>&, const std::vector<Region>&,
                                                   const juce::File& source, double sampleRate, juce::int64 length);
std::vector<Region> regionsFor (const std::vector<DriveRecord>&, const std::map<std::uint32_t, juce::String>& tracks,
                                double sampleRate, juce::int64 length);

// The level curve for a block after its ends were moved. The performed fades stay
// attached to the ends, and the level in between is held across any new material.
Curve levelForTrim (const Region&, double trimStart, double trimEnd);
// The same block after its edges were cut or split: what it plays does not change.
Region sliced (const Region&, double trimStart, double trimEnd, double cutStart, double cutEnd);
float levelAt (const Curve&, double seconds, float fallback = 1.0f);
// Straight lines between points: a step after a long hold needs a point just before it.
void appendStep (Curve&, double seconds, float value, double glideSeconds = 0.03);

struct TrackFiles
{
    juce::File original;
    std::array<juce::File, kStems> stems;
    bool separated = false;
    // The take played the DSP fast-tier stems (StemProvider's fast tier): the print
    // regenerates them from `original` as DeckPlayer::fillFastTierOffline does, so it
    // has what was heard, not the neural stems that may exist by now.
    bool fastTier = false;
};

struct Channel
{
    int slot = 0;
    juce::String letter;
    std::array<juce::File, kStems> files;
    bool separated = true;                // every track used real stems, not the quick split
    bool fastTier = false;                // some track was printed from the fast-tier stems it played
    bool stemPluginsUsed = false;         // some hosted plug-in is NOT in these prints
    std::array<juce::String, kStems> pluginsLeftOut;   // per stem: which, and why
    std::array<bool, kStems> pluginsPrinted {};        // per stem: its chain is in the print
    std::vector<Region> regions;
};

struct StemInserts
{
    std::shared_ptr<InsertChain> chain;   // null: printed dry
    std::vector<InsertMove> moves;
};
struct RenderSpec
{
    std::vector<DriveRecord> drive;
    std::map<std::uint32_t, TrackFiles> tracks;
    std::array<StemInserts, kStems> inserts;
    double sampleRate = 48000.0;
    juce::int64 length = 0;
};
inline constexpr int kPrintBlock = 512;
// Message thread. Copies each stem's take-start chain for printing. Returns, per stem,
// an empty string when the chain is printed (or there was none) and otherwise the
// plain reason it is left out. `atEnd` is the chain as the take finished.
juce::String prepareInserts (HostGraph&, const DriveLog::StemChain&, const HostGraph::PrintChain& atEnd,
                             double sampleRate, StemInserts& out);
// Worker thread. Writes one stem as 24-bit FLAC at kHeadroom. Returns false on cancel
// or on a read/write failure, leaving nothing behind; `why` then says what went wrong
// (it stays empty on a cancel).
bool renderStem (const RenderSpec&, int stem, const juce::File& destination,
                 const std::function<bool()>& shouldCancel, const std::function<void (float)>& progress = {},
                 juce::String* why = nullptr);
// All four stem files open and are as long as the song (the check loading them makes).
bool stemsReadable (const TrackFiles&);
inline constexpr float kHeadroom = 0.5f;  // files are written at half scale; curves undo it

// ── Re-drive: the channel rendered again from its source at another master tempo ──
// A print, and the channel recording, are stretched to the tempo the take was played
// at. Stretching them again for a tempo re-export is a second stretch of stretched
// audio. A re-drive plays the same instructions (the drive log) to the same player,
// with every time mapped to the new tempo, so the source is stretched once, straight
// to the export tempo. kWholeChannel renders the channel's stems summed as live
// (one stretch for the sum, as the deck had); a stem index renders that stem alone.
inline constexpr int kWholeChannel = -1;
struct Redrive
{
    std::vector<DriveRecord> drive;
    std::map<std::uint32_t, TrackFiles> tracks;
    std::array<DriveLog::StemChain, kStems> chains;   // the chains as printed (moves included)
    std::array<bool, kStems> chainPrinted {};         // false: the print was dry, so is the re-drive
    double sampleRate = 48000.0;
    juce::int64 length = 0;
    // The whole channel can be re-driven only from separated stem files (the fast tier
    // and the quick split are made from the mix, per stem).
    bool wholeAvailable() const;
};
// Every time in the log moved through `map` (performed seconds -> exported seconds),
// every tempo divided by the map's slope there, pitch kept as it was heard: a deck
// played at tape speed is key-locked at the pitch it had. Locked positions follow.
std::vector<DriveRecord> retimed (const std::vector<DriveRecord>&, const offline::TempoTimeMap&, double sampleRate);
std::vector<InsertMove> retimed (const std::vector<InsertMove>&, const offline::TempoTimeMap&, double sampleRate);
// Message thread (it opens plug-ins). The spec for one re-drive: a stem, with fresh
// copies of its chain, or kWholeChannel. Empty `why` when it can be made.
RenderSpec redriveSpec (HostGraph&, const Redrive&, int stem, const offline::TempoTimeMap&, juce::String& why);
bool saveRedrive (const Redrive&, const juce::File&);
std::shared_ptr<const Redrive> loadRedrive (const juce::File&);   // built-in inserts do not survive a reload

// Saved with the block that uses it, so an edited project can keep being edited.
juce::String toText (const Region&);
std::shared_ptr<const Region> fromText (const juce::String&);
} // namespace stemdeck::stemprint
