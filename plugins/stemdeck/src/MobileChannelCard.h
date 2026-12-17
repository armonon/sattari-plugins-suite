#pragma once

// One channel on the phone's Perform screen, and the facts shown about it. The
// words, colours and rules are the desktop board's (BlocksModel, StemBlock,
// showReadouts), so the two screens cannot say different things about one mix.
#include "MainPluginProcessor.h"
#include "MainPluginProcessorInternal.h"
#include "BeatSyncEngine.h"
#include "BlocksPerformView.h"
#include "ChannelNaming.h"
#include "KeyMatch.h"
#include "InputBody.h"
#include "MobileDesignTokens.h"
#include <array>
#include <atomic>

namespace stemdeck::mobile
{
namespace blk = stemdeck::blocks;
inline constexpr int kPhoneChannels = 4;

inline juce::String channelPrefix (int slot) { return "deck" + juce::String::charToString ((juce::juce_wchar) ('A' + slot)); }
inline juce::String channelLetter (int slot) { return juce::String::charToString ((juce::juce_wchar) ('A' + slot)); }
inline float readValue (MainPluginProcessor& p, const juce::String& id, float fallback = 0.0f)
{
    if (auto* value = p.parameters().getRawParameterValue (id)) return value->load();
    return fallback;
}
inline void writeValue (MainPluginProcessor& p, const juce::String& id, float value)
{
    if (auto* param = p.parameters().getParameter (id))
    {
        param->beginChangeGesture();
        param->setValueNotifyingHost (param->convertTo0to1 (value));
        param->endChangeGesture();
    }
}

// Reads the processor, owns no audio state. Beat grids are re-read only when a
// track, its analysis or its grid edits change.
class ChannelFacts
{
public:
    explicit ChannelFacts (MainPluginProcessor& p) : processor (p) {}

    std::pair<int, int> crossfadeEnds() const
    {
        const int left = juce::roundToInt (readValue (processor, "transitionFrom")), right = juce::roundToInt (readValue (processor, "transitionTo", 1.0f));
        return { left, right == left ? (left + 1) % kMaxChannels : right };   // same rule as processBlock
    }
    void setCrossfadeEnd (bool right, int slot)
    {
        const auto [left, other] = crossfadeEnds();
        const int current = right ? other : left, opposite = right ? left : other;
        if (slot == current) return;
        if (slot == opposite) writeValue (processor, right ? "transitionFrom" : "transitionTo", (float) current);   // trade ends
        writeValue (processor, right ? "transitionTo" : "transitionFrom", (float) slot);
    }

    blk::ChannelView view (int slot)
    {
        blk::ChannelView v;
        v.deckSlot = slot; v.mix.letter = channelLetter (slot);
        int channel = -1;
        for (int i = 0; i < processor.getNumChannels(); ++i) if (processor.getChannelSlot (i) == slot) channel = i;
        if (channel >= 0)
        {
            v.mix.isTrack = processor.getChannelType (channel) == ChannelType::trackDeck;
            v.mix.muted = processor.isChannelMuted (channel);
            for (int other = 0; ! v.mix.muted && other < processor.getNumChannels(); ++other)
                v.mix.muted = processor.isChannelSoloed (other) && ! processor.isChannelSoloed (channel);
        }
        if (! v.mix.isTrack) { v.title = displayChannelName (processor.getChannelName (channel)); v.mix.loaded = v.mix.playing = true; return v; }

        const auto prefix = channelPrefix (slot);
        const auto raw = [&] (const char* id, float fallback) { return readValue (processor, prefix + id, fallback); };
        v.mix.loaded = v.canPlay = processor.getDeckPath (slot).isNotEmpty();
        v.mix.playing = v.mix.loaded && raw ("Play", 0.0f) > 0.5f;
        v.mix.level = v.levelNorm = juce::jlimit (0.0f, 1.0f, raw ("Fader", 1.0f));
        v.levelText = juce::String (juce::roundToInt (v.levelNorm * 100.0f));
        v.title = v.mix.loaded ? juce::File (processor.getDeckPath (slot)).getFileNameWithoutExtension() : juce::String ("Empty");
        bool anySolo = false;
        for (int s = 0; s < blk::kNumStems; ++s)
            anySolo = (v.soloed[(size_t) s] = processor.isStemSoloed (slot, blk::kDisplayToProcessorStem[(size_t) s])) || anySolo;
        for (int s = 0; s < blk::kNumStems; ++s)
            v.mix.on[(size_t) s] = anySolo ? v.soloed[(size_t) s] : ! processor.isStemMuted (slot, blk::kDisplayToProcessorStem[(size_t) s]);
        const auto [left, right] = crossfadeEnds();
        const int curve = juce::roundToInt (readValue (processor, "transitionCurve"));
        const auto gains = stemdeck::processor_detail::crossfaderBusGains (readValue (processor, "crossfader", 0.5f),
            curve == 1 ? 1 : curve == 2 ? 2 : 0, curve == 3 || readValue (processor, "crossfaderReverse") > 0.5f);
        v.mix.send = slot == left ? gains.first : slot == right ? gains.second : 1.0f;
        v.positionSeconds = processor.getDeckPlayheadSeconds (slot);
        v.totalSeconds = processor.getDeckTotalSeconds (slot);
        if (! v.mix.loaded) { v.stateLine = "Add a track"; return v; }

        using namespace stemdeck::keymatch;
        const auto& facts = refresh (slot);
        const int interpretation = juce::roundToInt (raw ("TempoInterpretation", 0.0f));
        const double source = raw ("Bpm", 0.0f);
        v.trackBpm = source * BeatSyncEngine::interpretationFactor (BeatSyncEngine::tempoInterpretationFromChoice (interpretation));
        const bool synced = readValue (processor, "beatSync") > 0.5f && raw ("Sync", 0.0f) > 0.5f;
        v.bpm = synced ? (double) readValue (processor, "masterBpm", 120.0f) : v.trackBpm;
        v.bpmUnsure = (facts.detectedBpm <= 1.0 && std::abs (source - 120.0) < 0.05)
                   || (facts.tempoDisputed && interpretation == 0 && std::abs (source - facts.detectedBpm) < 0.05);
        const float manual = raw ("Pitch", 0.0f);
        const auto key = transposed (processor.getDeckTrackKey (slot), processor.getDeckKeyMatchShift (slot) + juce::roundToInt (manual));
        v.key = key.valid() ? camelotLabel (key) : juce::String();
        const double drift = synced && v.trackBpm > 1.0 && raw ("KeyLock", 1.0f) < 0.5f ? 12.0 * std::log2 (v.bpm / v.trackBpm) : 0.0;
        v.keyUnsure = key.valid() && ((facts.keyUnsure && juce::roundToInt (raw ("KeyTarget", 0.0f)) == 0)
                                      || std::abs (manual - std::round (manual)) > 0.2f || std::abs (drift) > 0.3);
        v.beatsPerBar = facts.grid.meter;
        v.hasBeats = facts.grid.seconds.size() > 1;
        v.gridWaiting = processor.hasWaitingDeckAnalysis (slot);
        v.gridHeldByTake = v.gridWaiting && (processor.isMasterRecording() || processor.isIntentCaptureActive());

        using RS = MainPluginProcessor::StemReadinessState;
        const auto ready = processor.getDeckStemReadiness (slot);
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
            if (const auto audio = processor.getDeckStemLoadedAudio (slot, lane); audio != nullptr && audio->progressive == nullptr) v.separated = true;
        const juce::String transport = v.mix.muted ? "Muted" : v.mix.playing ? "Playing" : v.positionSeconds > 0.05 ? "Paused" : "Ready";
        if (! ready.sourcePlayable)                                  v.stateLine = "Loading";
        else if (ready.originalMixPlayback && ready.hasStemAudio)    v.stateLine = transport + ", original mix";
        else if (ready.working || (ready.state == RS::buffering && ready.canPrepare))
            v.stateLine = transport + ", separating " + juce::String (juce::roundToInt (ready.progress * 100.0f)) + "%";
        else if (! ready.hasStemAudio || (! ready.canPrepare && ready.progress < 0.999f)) v.stateLine = transport + ", quick stems";
        else if (ready.progress < 0.999f)                            v.stateLine = transport + ", stems not finished";
        else                                                         v.stateLine = transport;
        return v;
    }

    std::vector<blk::ChannelView> all()
    {
        std::vector<blk::ChannelView> views;
        for (int slot = 0; slot < kPhoneChannels; ++slot) views.push_back (view (slot));
        using namespace stemdeck::keymatch;
        const auto keyOf = [&] (int slot) { return transposed (processor.getDeckTrackKey (slot), processor.getDeckKeyMatchShift (slot)
                                                                + juce::roundToInt (readValue (processor, channelPrefix (slot) + "Pitch"))); };
        for (auto& a : views)
            for (const auto& b : views)
                if (&a != &b && a.clashesWith.isEmpty() && a.key.isNotEmpty() && b.key.isNotEmpty() && b.mix.heard()
                    && ! compatible (keyOf (a.deckSlot), keyOf (b.deckSlot)))
                    a.clashesWith = b.mix.letter;
        return views;
    }

    // Do the crossfader's two ends line up, and which of them may be moved unheard?
    blk::Crossfade crossfade (const std::vector<blk::ChannelView>& views)
    {
        blk::Crossfade c;
        c.value = readValue (processor, "crossfader", 0.5f);
        const auto [left, right] = crossfadeEnds();
        c.left = channelLetter (left); c.right = channelLetter (right);
        blk::BeatSide sides[2]; float loud[2] {};
        for (int end = 0; end < 2; ++end)
        {
            const int slot = end == 0 ? left : right;
            sides[end].letter = channelLetter (slot);
            for (const auto& v : views)
                if (v.deckSlot == slot && v.mix.isTrack)
                {
                    sides[end].playing = v.mix.playing; sides[end].bpm = v.bpm; sides[end].meter = v.beatsPerBar;
                    loud[end] = v.mix.level * v.mix.send;
                    sides[end].now = blk::beatAt (tracks[(size_t) slot].grid, v.positionSeconds);
                }
        }
        c.match = blk::describeBeatMatch (sides[0], sides[1]);
        c.moveRight = loud[1] <= loud[0] + 0.01f;
        return c;
    }
    bool lineUp()
    {
        const auto [left, right] = crossfadeEnds();
        const bool moveRight = crossfade (all()).moveRight;
        return processor.matchDecksToLeader (moveRight ? left : right, 4, moveRight ? right : left);
    }
    blk::BeatNow beat (int slot) const { return blk::beatAt (tracks[(size_t) slot].grid, processor.getDeckPlayheadSeconds (slot)); }

private:
    struct Track { juce::String stamp; blk::BeatGrid grid; double detectedBpm = 0.0; bool tempoDisputed = false, keyUnsure = false; };
    const Track& refresh (int slot)
    {
        const auto prefix = channelPrefix (slot);
        auto stamp = processor.getDeckAnalysisStamp (slot);
        for (const char* id : { "Bpm", "BeatOffset", "Downbeat", "TempoInterpretation", "SyncMode", "LiveKey" })
            stamp << '|' << juce::String (readValue (processor, prefix + id), 3);
        stamp << '|' << processor.getDeckWarpMarkerRevision (slot);
        auto& track = tracks[(size_t) slot];
        if (stamp == track.stamp) return track;
        const auto analysis = processor.getDeckActiveAnalysis (slot);
        track = { stamp, {}, analysis.detectedBpm, analysis.tempoDisputed(), analysis.keyLowConfidence };
        int first = -1, second = -1;
        const auto lines = processor.getDeckBeatGridLines (slot);
        for (int i = 0; i < (int) lines.size(); ++i)
        {
            track.grid.seconds.push_back (lines[(size_t) i].sourceSeconds);
            if (lines[(size_t) i].downbeat) { if (first < 0) first = i; else if (second < 0) second = i; }
        }
        track.grid.firstDownbeat = juce::jmax (0, first);
        track.grid.meter = second > first && first >= 0 ? second - first : juce::jlimit (1, 12, analysis.beatsPerBar);
        // With no downbeat set by hand the grid lines count from the song's first beat,
        // but lining up (matchDecksToLeader) counts from the detected downbeat. Count
        // like the line-up does, or it lands on the bar and the screen says it did not.
        const auto audio = processor.getDeckLoadedAudio (slot);
        if (audio != nullptr && audio->sourceSampleRate > 0.0 && ! track.grid.seconds.empty()
            && std::abs (readValue (processor, prefix + "Downbeat")) < 1.0e-6f && std::abs (readValue (processor, prefix + "BeatOffset")) < 1.0e-6f)
        {
            const double downbeat = analysis.downbeatSample / audio->sourceSampleRate;
            const auto& beats = track.grid.seconds;
            const auto nearest = std::min_element (beats.begin(), beats.end(), [downbeat] (double a, double b) { return std::abs (a - downbeat) < std::abs (b - downbeat); });
            track.grid.firstDownbeat = (int) (nearest - beats.begin()) % track.grid.meter;
        }
        return track;
    }
    MainPluginProcessor& processor;
    std::array<Track, MainPluginProcessor::numDecks> tracks;
};

// The waveform pictures of one song and its four stems, read on a worker thread.
class StemPictures
{
public:
    static constexpr int kPoints = 512;
    using Peaks = std::array<std::vector<float>, blk::kNumStems>;
    std::function<void (int slot, const Peaks&)> onReady;

    explicit StemPictures (MainPluginProcessor& p) : processor (p) {}
    ~StemPictures() { *cancelled = true; jobs.removeAllJobs (true, -1); }    // each job polls the flag

    const Peaks* get (int slot) const { const auto& e = entries[(size_t) slot]; return e.ready ? &e.peaks : nullptr; }
    // Starts a read when the channel holds other audio than the picture shows.
    void update (int slot)
    {
        auto& e = entries[(size_t) slot];
        auto song = processor.getDeckLoadedAudio (slot);
        std::array<std::shared_ptr<const DeckPlayer::LoadedAudio>, blk::kNumStems> stems;
        juce::String wanted = song != nullptr ? juce::String (song->identity) : juce::String();
        for (int s = 0; s < blk::kNumStems; ++s)
        {
            auto audio = processor.getDeckStemLoadedAudio (slot, blk::kDisplayToProcessorStem[(size_t) s] + DeckPlayer::drumsStem);
            // Stems still arriving in pieces have no whole file to measure.
            if (audio != nullptr && audio->progressive == nullptr && audio->numSourceSamples() > 0) stems[(size_t) s] = audio;
            wanted << '/' << (stems[(size_t) s] != nullptr ? juce::String (stems[(size_t) s]->identity) : juce::String ("-"));
        }
        if (wanted == e.wanted) return;
        e.wanted = wanted;
        if (song == nullptr) { e.ready = false; e.peaks = {}; if (onReady) onReady (slot, e.peaks); return; }
        jobs.addJob ([this, slot, song, stems, wanted, stop = cancelled]
        {
            auto result = std::make_shared<Peaks>();
            const bool needSong = std::any_of (stems.begin(), stems.end(), [] (const auto& s) { return s == nullptr; });
            const auto whole = needSong ? read (*song, *stop) : std::vector<float>();
            for (int s = 0; s < blk::kNumStems; ++s) (*result)[(size_t) s] = stems[(size_t) s] != nullptr ? read (*stems[(size_t) s], *stop) : whole;
            juce::MessageManager::callAsync ([this, stop, slot, wanted, result]
            {
                if (*stop) return;
                auto& entry = entries[(size_t) slot];
                if (entry.wanted != wanted) return;
                entry.ready = true; entry.peaks = std::move (*result);
                if (onReady) onReady (slot, entry.peaks);
            });
        });
    }

private:
    static std::vector<float> read (const DeckPlayer::LoadedAudio& audio, const std::atomic<bool>& stop)
    {
        std::vector<float> out ((size_t) kPoints, 0.0f);
        if (audio.streamed == nullptr)
        {
            const int total = audio.audio.getNumSamples();
            for (int i = 0; i < kPoints && total > 0 && ! stop; ++i)
            {
                const int start = (int) ((juce::int64) i * total / kPoints), end = (int) ((juce::int64) (i + 1) * total / kPoints);
                if (end > start) out[(size_t) i] = juce::jmin (1.0f, audio.audio.getMagnitude (start, end - start));
            }
            return out;
        }
        juce::AudioFormatManager formats; formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (juce::File (audio.path)));
        if (reader == nullptr || reader->lengthInSamples <= 0) return out;
        for (int i = 0; i < kPoints && ! stop; ++i)
        {
            const auto start = reader->lengthInSamples * i / kPoints, end = reader->lengthInSamples * (i + 1) / kPoints;
            juce::Range<float> level[2];
            reader->readMaxLevels (start, juce::jmax<juce::int64> (1, end - start), level, juce::jmin (2, (int) reader->numChannels));
            for (const auto& l : level) out[(size_t) i] = juce::jmax (out[(size_t) i], juce::jmin (1.0f, juce::jmax (std::abs (l.getStart()), std::abs (l.getEnd()))));
        }
        return out;
    }
    struct Entry { juce::String wanted; bool ready = false; Peaks peaks; };
    MainPluginProcessor& processor;
    std::array<Entry, MainPluginProcessor::numDecks> entries;
    std::shared_ptr<std::atomic<bool>> cancelled { std::make_shared<std::atomic<bool>> (false) };
    juce::ThreadPool jobs { juce::ThreadPoolOptions{}.withThreadName ("Waveform pictures").withNumberOfThreads (1) };
};

class ChannelCard final : public juce::Component
{
public:
    ChannelCard (MainPluginProcessor& p, ChannelFacts& f) : processor (p), facts (f), pictures (p)
    {
        for (auto* c : std::initializer_list<juce::Component*> { &play, &start, &tempo, &key, &audioMode, &more, &load, &position, &level, &newGrid, &choose, &other })
            addChildComponent (c);
        play.filled = true; play.onClick = [this] { togglePlay(); };
        start.onClick = [this] { writeValue (processor, prefix() + "Play", 0); processor.rewindDeck (slot); };
        more.quiet = true; more.onClick = [this] { if (onMore) onMore ({}); };
        load.quiet = true; load.onClick = [this] { if (onLoad) onLoad(); };
        choose.filled = true; choose.onClick = [this] { if (onLoad) onLoad(); };
        other.onClick = [this] { if (onChangeType) onChangeType(); };
        tempo.onClick = [this] { if (onMore) onMore ("Tempo"); };
        key.onClick = [this] { if (onMore) onMore ("Tempo"); };
        position.setTitle ("Position in the track. Drag to move.");
        position.onSeek = [this] (float n) { processor.seekDeckSeconds (slot, n * processor.getDeckTotalSeconds (slot)); refresh(); };
        level.setScrollWheelEnabled (false);
        level.onDragStart = [this] { if (auto* q = processor.parameters().getParameter (prefix() + "Fader")) q->beginChangeGesture(); };
        level.onDragEnd   = [this] { if (auto* q = processor.parameters().getParameter (prefix() + "Fader")) q->endChangeGesture(); };
        level.onValueChange = [this]
        {
            if (auto* q = processor.parameters().getParameter (prefix() + "Fader")) q->setValueNotifyingHost (q->convertTo0to1 ((float) level.getValue()));
            level.setReadout (juce::String (juce::roundToInt (level.getValue() * 100.0)));
        };
        audioMode.onClick = [this] { showAudioMenu(); };
        newGrid.filled = true;
        newGrid.onClick = [this]
        {
            if (! processor.applyWaitingDeckAnalysis (slot) && onNote) onNote ("The new grid waits until this take stops");
            refresh();
        };
        for (int s = 0; s < blk::kNumStems; ++s)
        {
            stems[(size_t) s] = std::make_unique<blk::StemBlock> (s);
            auto& block = *stems[(size_t) s];
            block.setTooltip ("Tap to switch this stem on or off");
            block.onSwitch = [this, s] (bool alone)
            {
                const int stem = blk::kDisplayToProcessorStem[(size_t) s];
                processor.setDeckOriginalMixPlayback (slot, false);
                if (alone) processor.setStemSoloedDispatched (slot, stem, ! processor.isStemSoloed (slot, stem));
                else if (anyStemAlone())
                {
                    // As on the desktop board: a tap while one stem is alone brings this
                    // one in (or out) too, so what is heard becomes the switches.
                    std::array<bool, blk::kNumStems> want {};
                    for (int at = 0; at < blk::kNumStems; ++at) want[(size_t) at] = processor.isStemSoloed (slot, at) != (at == stem);
                    for (int at = 0; at < blk::kNumStems; ++at) processor.setStemMutedDispatched (slot, at, ! want[(size_t) at]);
                    for (int at = 0; at < blk::kNumStems; ++at) if (processor.isStemSoloed (slot, at)) processor.setStemSoloedDispatched (slot, at, false);
                }
                else       processor.setStemMutedDispatched (slot, stem, ! processor.isStemMuted (slot, stem));
                refresh();
            };
            addChildComponent (block);
        }
        pictures.onReady = [this] (int ready, const StemPictures::Peaks&) { if (ready == slot) showPictures(); };
        setSlot (0, true);
    }
    std::function<void (juce::String section)> onMore;
    std::function<void()> onLoad, onChangeType;
    bool anyStemAlone() const
    {
        for (int s = 0; s < blk::kNumStems; ++s) if (processor.isStemSoloed (slot, s)) return true;
        return false;
    }
    std::function<void (juce::String)> onNote;

    void setSlot (int next, bool force = false)
    {
        if (next == slot && ! force) return;
        slot = juce::jlimit (0, kPhoneChannels - 1, next);
        const auto who = "channel " + channelLetter (slot);
        play.setTitle ("Play or pause " + who); start.setTitle ("Return " + who + " to the start");
        more.setTitle ("Open " + who + " tools"); load.setTitle ("Choose a track for " + who); choose.setTitle ("Choose audio for " + who);
        other.setTitle ("Use a voice or an instrument on " + who); level.setTitle ("Level of " + who);
        newGrid.setTitle ("Use the new beat grid for " + who); audioMode.setTitle ("Original song or stems on " + who);
        for (auto* b : { &play, &start, &more, &load, &choose, &other, &newGrid, &audioMode }) b->setTooltip (b->getTitle());
        showPictures(); refresh(); resized();
    }
    void refresh()
    {
        view = facts.view (slot);
        pictures.update (slot);
        const bool loaded = view.mix.loaded;
        if (loaded != wasLoaded || view.gridWaiting != newGrid.isVisible()) { wasLoaded = loaded; resized(); }
        if (view.title != shownTitle || view.stateLine != shownState) { shownTitle = view.title; shownState = view.stateLine; repaint (0, 0, getWidth(), 48); }
        if (! loaded) return;
        const auto ready = processor.getDeckStemReadiness (slot);
        const auto icon = view.mix.playing ? Icon::pause : Icon::play;
        if (play.icon != icon) { play.icon = icon; play.repaint(); }
        play.setEnabled (ready.sourcePlayable); start.setEnabled (ready.sourcePlayable); audioMode.setEnabled (ready.sourcePlayable);
        const bool original = ready.originalMixPlayback && ready.hasStemAudio;
        if (const juce::String caption = original ? "Original" : "Stems"; audioMode.caption != caption) { audioMode.caption = caption; audioMode.repaint(); }
        auto shown = view;
        for (const auto& v : facts.all()) if (v.deckSlot == slot) shown.clashesWith = v.clashesWith;
        blk::showReadouts (tempo, key, shown);
        position.set (view.positionSeconds, view.totalSeconds);
        level.setValue (view.levelNorm, juce::dontSendNotification); level.setReadout (view.levelText);
        for (int s = 0; s < blk::kNumStems; ++s)
        {
            auto& block = *stems[(size_t) s];
            block.setStemState (view.mix.on[(size_t) s], view.soloed[(size_t) s], view.separated, view.mix.letter);
            block.setPlayheadNorm (view.totalSeconds > 0 ? (float) (view.positionSeconds / view.totalSeconds) : 0.0f);
            // Before any stems exist the quick split answers these, as on the desktop. Only
            // a place whose stems are still missing is held: a cut there would pause the song.
            block.setEnabled (ready.controlsReady || ! ready.hasStemAudio || ! view.mix.on[(size_t) s]);
            block.setAlpha (original ? 0.45f : 1.0f);          // the whole song plays, not its stems
        }
    }
    void paint (juce::Graphics& g) override
    {
        if (! wasLoaded)
        {
            label (g, "Channel " + channelLetter (slot) + " is empty", { 0, (float) choose.getY() - 60, (float) getWidth(), 26 }, 20, text, true, juce::Justification::centred);
            label (g, "Pick a song, a voice or an instrument.", { 0, (float) choose.getY() - 32, (float) getWidth(), 20 }, 13, muted, false, juce::Justification::centred);
            return;
        }
        const float right = (float) (getWidth() - 96);
        label (g, view.title, { 0, 2, right, 25 }, 18, text, true);
        label (g, view.stateLine, { 0, 26, right, 17 }, 12, muted);
    }
    void resized() override
    {
        const int w = getWidth(), h = getHeight();
        const bool loaded = wasLoaded;
        for (auto* c : std::initializer_list<juce::Component*> { &play, &tempo, &key, &audioMode, &more, &load, &position }) c->setVisible (loaded);
        for (auto& s : stems) s->setVisible (loaded);
        choose.setVisible (! loaded); other.setVisible (! loaded);
        newGrid.setVisible (loaded && view.gridWaiting);
        const bool narrow = w < 320;                       // the position strip still rewinds
        start.setVisible (loaded && ! narrow);
        level.setVisible (false);
        if (w <= 0 || h <= 0) return;
        if (! loaded)
        {
            const int y = juce::jmax (64, h / 2 - 20), wide = juce::jmin (w, 320);
            choose.setBounds ((w - wide) / 2, y, wide, 48); other.setBounds ((w - wide) / 2, y + 56, wide, 44);
            return;
        }
        const int gap = h < 270 ? 3 : 6, row = minimumTouch;
        more.setBounds (w - 44, 0, 44, 44); load.setBounds (w - 92, 0, 44, 44);
        int y = h < 270 ? 44 : 48;
        {
            juce::Rectangle<int> r (0, y, w, row);
            play.setBounds (r.removeFromLeft (narrow ? 56 : 68)); r.removeFromLeft (gap);
            if (! narrow) { start.setBounds (r.removeFromLeft (44)); r.removeFromLeft (gap); }
            audioMode.setBounds (r.removeFromRight (74)); r.removeFromRight (gap);
            key.setBounds (r.removeFromRight (narrow ? 48 : 54)); r.removeFromRight (gap);
            tempo.setBounds (r);
            y += row + gap;
        }
        {
            juce::Rectangle<int> r (0, y, w, row);
            if (newGrid.isVisible()) { newGrid.setBounds (r.removeFromRight (86)); r.removeFromRight (gap); }
            position.setBounds (r); y += row + gap;
        }
        const bool showLevel = h - y >= 2 * 64 + gap + row + gap;
        if (showLevel) { level.setVisible (true); level.setBounds (0, h - row, w, row); }
        const int bottom = showLevel ? h - row - gap : h, tall = juce::jmax (row, (bottom - y - gap) / 2), half = (w - gap) / 2;
        for (int s = 0; s < blk::kNumStems; ++s)
            stems[(size_t) s]->setBounds ((s & 1) * (half + gap), y + (s / 2) * (tall + gap), half, tall);
    }
    // The least height that keeps every control a full touch target.
    static constexpr int minimumHeight = 44 + 44 + 3 + 44 + 3 + 44 + 3 + 44;

private:
    juce::String prefix() const { return channelPrefix (slot); }
    void togglePlay()
    {
        processor.stopLibraryPreview(); processor.stopArrangement();
        writeValue (processor, prefix() + "Play", readValue (processor, prefix() + "Play") > .5f ? 0.f : 1.f);
        refresh();
    }
    void showPictures()
    {
        const auto* peaks = pictures.get (slot);
        for (int s = 0; s < blk::kNumStems; ++s) stems[(size_t) s]->setPeaks (peaks != nullptr ? (*peaks)[(size_t) s] : std::vector<float>());
    }
    void showAudioMenu()
    {
        const auto state = processor.getDeckStemReadiness (slot);
        juce::PopupMenu menu; menu.addSectionHeader (state.detail);
        menu.addItem (1, "Original song", state.sourcePlayable, state.originalMixPlayback || ! state.hasStemAudio);
        menu.addItem (2, "Four stems", state.hasStemAudio, ! state.originalMixPlayback && state.hasStemAudio);
        menu.addSeparator();
        menu.addItem (3, "Separate the stems", state.sourcePlayable && state.canPrepare && ! state.working);
        menu.addItem (4, "Stop separating", state.working);
        juce::Component::SafePointer<ChannelCard> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&audioMode), [safe, at = slot] (int choice)
        {
            if (safe == nullptr) return;
            if (choice == 1 || choice == 2) safe->processor.setDeckOriginalMixPlayback (at, choice == 1);
            else if (choice == 3) safe->processor.requestDeckAiStemsAsync (at);
            else if (choice == 4) safe->processor.cancelDeckAiStems (at);
            safe->refresh();
        });
    }
    MainPluginProcessor& processor; ChannelFacts& facts;
    StemPictures pictures;
    int slot = 0;
    bool wasLoaded = false;
    blk::ChannelView view;
    juce::String shownTitle, shownState;
    TouchButton play { {}, Icon::play }, start { "Start" }, more { {}, Icon::more }, load { {}, Icon::plus },
                audioMode { "Stems" }, newGrid { "New grid" }, choose { "Choose a song", Icon::plus }, other { "Voice or instrument", Icon::mic };
    blk::ReadoutButton tempo, key;
    blk::PositionStrip position;
    blk::LevelBar level;
    std::array<std::unique_ptr<blk::StemBlock>, blk::kNumStems> stems;
};

// A channel's tab: its letter, what is on it and whether it plays.
class ChannelTile final : public juce::Button
{
public:
    explicit ChannelTile (int at) : juce::Button ("Channel " + channelLetter (at)), slot (at)
    { setTitle ("Show channel " + channelLetter (at)); setTooltip (getTitle()); }
    void show (bool isSelected, bool isPlaying, const juce::String& words)
    {
        if (selected == isSelected && playing == isPlaying && name == words) return;
        selected = isSelected; playing = isPlaying; name = words; setToggleState (selected, juce::dontSendNotification); repaint();
    }
    void paintButton (juce::Graphics& g, bool, bool down) override
    {
        const auto r = getLocalBounds().toFloat();
        const auto face = selected ? ink : raised, words = selected ? onInk : ink;
        g.setColour (down ? face.interpolatedWith (words, .16f) : face); g.fillRoundedRectangle (r, radius);
        auto inner = r.reduced (9, getHeight() < 50 ? 4 : 6);
        auto top = inner.removeFromTop (21);
        label (g, channelLetter (slot), top.removeFromLeft (20), 17, words, true);
        if (playing) blk::paintkit::playGlyph (g, juce::Rectangle<float> (8, 9).withCentre ({ top.getRight() - 5, top.getCentreY() }), false, words);
        label (g, name, inner.removeFromBottom (16), 11, selected ? barMuted : muted);
        if (hasKeyboardFocus (true)) { g.setColour (words); g.drawRoundedRectangle (r.reduced (2), radius, 2); }
    }
private:
    const int slot;
    bool selected = false, playing = false;
    juce::String name;
};
} // namespace stemdeck::mobile
