// BLOCKS arrange wiring: builds the model from the arrangement's own clips every UI
// tick and turns each gesture into one undoable edit on them.
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"

using namespace sdedit;
namespace blk = stemdeck::blocks;

namespace
{
constexpr int kMidiBlock = 100000;      // clip numbers from here up are MIDI clips: shown, edited in the piano roll
// The timeline shouts its captured lane names; this screen does not.
juce::String rowName (const juce::String& name)
{
    if (name == "INPUT RAW") return "Mic";
    if (name.isEmpty() || name != name.toUpperCase()) return name;
    auto words = juce::StringArray::fromTokens (name.toLowerCase(), false);
    for (auto& w : words) w = w.substring (0, 1).toUpperCase() + w.substring (1);
    return words.joinIntoString (" ");
}
juce::String letterFor (int channel)
{ return juce::isPositiveAndBelow (channel, 26) ? juce::String::charToString ((juce::juce_wchar) ('A' + channel)) : juce::String(); }
}

bool MainPluginEditor::wantsBlocksArrange() const
{
    return pianoRollButton.getToggleState() && ! pianoRoll.isVisible() && ! mixerButton.getToggleState()
        && ! sessionButton.getToggleState() && ! libraryVisible && ! browserVisible
        && ! arrangeDetailOpen && ! advancedVisible;
}

void MainPluginEditor::showArrangeDetail (bool detailed)
{
    arrangeDetailOpen = detailed;
    if (! detailed && advancedVisible)
    {
        advancedVisible = false;
        advancedToggle.setToggleState (false, juce::dontSendNotification);
    }
    resized();
    repaint();
}

void MainPluginEditor::layoutBlocksArrange()
{
    const bool show = wantsBlocksArrange();
    if (! show)
    {
        blocksArrange.setVisible (false);
        blocksArrange.setBounds ({});
        return;
    }
    const bool arriving = ! blocksArrange.isVisible();
    blocksArrange.setBounds (getLocalBounds().withTop (headerBarBounds.getBottom()));
    blocksArrange.setVisible (true);
    if (arriving) { blocksArrange.toFront (false); blocksArrange.peaksChanged(); refreshBlocksArrange(); }
}

void MainPluginEditor::serviceStemPrints()
{
    const auto* prints = processorRef.getStemPrints (arrangementView.getTakeMaster());
    if (prints == nullptr || prints->empty() || ! arrangementView.isAsCaptured() || arrangementView.hasStemBlocks()) return;
    // Only a take nobody has touched is switched over by itself. An edited one gets
    // the offer in the action bar instead.
    if (arrangementView.applyStemPrints (*prints)) syncCurrentTakeToHistory();
}

void MainPluginEditor::editBlock (const std::function<bool()>& edit)
{
    auto before = arrangementView.captureFullState();
    if (! edit()) return;
    arrangementView.commitEdit (std::move (before));
    restartArrangementIfPlaying();
    refreshBlocksArrange();
}

// Rebuild the playback schedule so an edit is heard where the mix is now.
void MainPluginEditor::restartArrangementIfPlaying()
{
    if (! processorRef.isArrangementPlaying()) return;
    arrangementCursorSeconds = processorRef.getArrangementPositionSeconds();
    startArrangementPlayback();
}

void MainPluginEditor::refreshBlocksArrange()
{
    if (! blocksArrange.isVisible()) return;
    using View = ArrangementRecorderView;
    auto& view = arrangementView;
    const auto& clips = view.getClips();
    blk::ArrangeModel m;

    bool assumed = false;
    const double bpm = juce::jlimit (40.0, 240.0, arrangementPerformedBpm (assumed));
    m.barSeconds = 240.0 / bpm;
    m.tempo = juce::String (bpm, 1) + " BPM";
    m.recording = processorRef.isMasterRecording();
    m.playing = processorRef.isArrangementPlaying();
    m.seconds = view.contentSeconds();
    m.canUndo = view.canUndo();
    const bool stems = view.hasStemBlocks();

    auto addRow = [&] (int lane)
    {
        const auto& track = view.getTrackState (lane);
        blk::ArrangeRow row;
        row.lane = lane;
        row.on = view.laneAudible (lane);
        row.name = rowName (track.name);
        for (int i = 0; i < (int) clips[(size_t) lane].size(); ++i)
        {
            const auto& c = clips[(size_t) lane][(size_t) i];
            if (! c.active) continue;
            blk::ArrangeBlock b;
            b.lane = lane; b.clip = i;
            b.start = c.timelineStartSeconds; b.end = c.timelineEndSeconds();
            b.head = c.fadeInSeconds; b.tail = c.fadeOutSeconds;
            b.title = c.label.isNotEmpty() ? c.label : c.file.getFileNameWithoutExtension();
            if (c.performed != nullptr)
            {
                row.stem = c.performed->stem;
                b.letter = letterFor (c.sourceChannel);
                b.head = juce::jmax (b.head, c.performed->head);
                b.tail = juce::jmax (b.tail, c.performed->tail);
            }
            else if (track.type == View::TrackType::Performance) b.letter = letterFor (lane);
            if (b.head < 0.05) b.head = 0.0;
            if (b.tail < 0.05) b.tail = 0.0;
            b.head = juce::jmin (b.head, b.end - b.start); b.tail = juce::jmin (b.tail, b.end - b.start - b.head);
            row.blocks.push_back (std::move (b));
        }
        for (int i = 0; i < view.numMidiClips (lane); ++i)
        {
            const auto* c = view.midiClipData (lane, i);
            if (c == nullptr || ! c->active) continue;
            double beats = 4.0;
            for (const auto& n : c->notes) beats = juce::jmax (beats, n.startBeats + n.lengthBeats);
            const double project = juce::jlimit (40.0, 240.0, (double) processorRef.parameters().getRawParameterValue ("masterBpm")->load());
            blk::ArrangeBlock b;
            b.lane = lane; b.clip = kMidiBlock + i; b.title = "Notes"; b.hasAudio = false;
            b.start = c->timelineStartSeconds; b.end = b.start + beats * 60.0 / project;
            m.seconds = juce::jmax (m.seconds, b.end);
            row.blocks.push_back (std::move (b));
        }
        std::stable_sort (row.blocks.begin(), row.blocks.end(), [] (const auto& a, const auto& b) { return a.start < b.start; });
        const bool stemRow = stems && track.type == View::TrackType::StemLayer;
        if (stemRow && row.stem < 0)
            for (int s = 0; s < blk::kNumStems; ++s) if (track.name == blk::stemName (s)) row.stem = s;
        if (row.blocks.empty() && ! (stemRow && row.stem >= 0)) return;
        // Every take records the mic input and the send return, used or not. A lane that
        // is silent from end to end has nothing to arrange; it stays in All tracks.
        if (! stemRow && view.numMidiClips (lane) == 0 && view.isSilent (lane)) return;
        m.rows.push_back (std::move (row));
    };
    if (view.hasArrangement())
    {
        for (int lane = 0; lane < View::numLanes; ++lane)
            if (view.getTrackState (lane).type == View::TrackType::StemLayer) addRow (lane);
        for (int lane = 0; lane < View::numLanes; ++lane)
            if (view.getTrackState (lane).type != View::TrackType::StemLayer) addRow (lane);
        // Only the mix itself was captured: playback falls back to it, so show it.
        if (m.rows.empty()) { addRow (View::masterLane); if (! m.rows.empty()) m.rows[0].name = "Whole mix"; }
    }
    m.hasTake = ! m.rows.empty();
    m.position = m.playing ? processorRef.getArrangementPositionSeconds() : juce::jmin (arrangementCursorSeconds, m.seconds);

    // ── What is happening to this take ───────────────────────────────────────
    const auto* print = processorRef.getStemPrintStatus (view.getTakeMaster());
    juce::String note;
    using State = MainPluginProcessor::StemPrintState;
    if (print != nullptr && ! stems)
    {
        if (print->state == State::printing)
            note = print->waitingForSeparation ? juce::String ("Waiting for this take's stems to finish separating.")
                                               : "Splitting this take into stems, " + juce::String (juce::roundToInt (print->progress * 100.0f)) + "%.";
        else if (print->state == State::failed) note = print->message;
        else if (const auto* prints = processorRef.getStemPrints (view.getTakeMaster()); prints != nullptr && ! prints->empty() && view.hasArrangement())
            m.offer = "Split into stems";
    }
    if (stems)
        if (const auto* prints = processorRef.getStemPrints (view.getTakeMaster()))
        {
            // Hosted stem plug-ins are printed into the blocks. Only the ones that
            // could not be are named, with the reason.
            juce::StringArray rough, fast, plugins, unnamed;
            for (const auto& c : *prints)
            {
                if (c.fastTier) fast.add (c.letter);
                else if (! c.separated) rough.add (c.letter);
                bool named = false;
                for (int stem = 0; stem < (int) c.pluginsLeftOut.size(); ++stem)
                    if (c.pluginsLeftOut[(size_t) stem].isNotEmpty())
                    {
                        plugins.add (c.letter + " " + blk::stemName (stem).toLowerCase() + ": " + c.pluginsLeftOut[(size_t) stem]);
                        named = true;
                    }
                if (c.stemPluginsUsed && ! named) unnamed.add (c.letter);
            }
            if (! rough.isEmpty()) note = blk::joinWords (rough) + (rough.size() == 1 ? " uses" : " use") + " the quick split, so its stems are rough.";
            if (! fast.isEmpty())
                note << (note.isEmpty() ? "" : " ") << blk::joinWords (fast) << " played the quick stems made while the song loaded, so "
                     << (fast.size() == 1 ? "its blocks are" : "their blocks are") << " those, as heard.";
            if (! plugins.isEmpty()) note << (note.isEmpty() ? "" : " ") << "Left out of these blocks, " << plugins.joinIntoString ("; ") << ".";
            if (! unnamed.isEmpty()) note << (note.isEmpty() ? "" : " ") << "A plug-in used on the stems of " << blk::joinWords (unnamed) << " during the take was removed before it ended, so it is not in these blocks.";
        }

    // ── The selected block ───────────────────────────────────────────────────
    m.emptyTitle = m.recording ? "Recording" : "No take yet";
    m.emptyDetail = m.recording ? "Your mix lands here as blocks when you finish."
                                : "Record a mix and it lands here as blocks you can pull longer, fade and hand over.";
    m.words.headline = ! m.hasTake ? juce::String ("Arrange") : m.recording ? juce::String ("Recording") : juce::String ("Pick a block");
    m.words.detail = note.isNotEmpty() ? note : m.hasTake ? juce::String ("Click one to change where it ends, or drag its edge.") : juce::String();
    const bool valid = juce::isPositiveAndBelow (blockLane, View::numEditableLanes)
                    && juce::isPositiveAndBelow (blockClip, (int) clips[(size_t) blockLane].size())
                    && clips[(size_t) blockLane][(size_t) blockClip].active;
    if (valid)
    {
        const auto& c = clips[(size_t) blockLane][(size_t) blockClip];
        m.selectedLane = blockLane; m.selectedClip = blockClip;
        blk::BlockFacts f;
        f.part = c.performed != nullptr ? blk::stemName (c.performed->stem) : view.getTrackState (blockLane).name;
        f.title = c.label.isNotEmpty() ? c.label : c.file.getFileNameWithoutExtension();
        if (f.title == f.part) f.title.clear();
        f.barSeconds = m.barSeconds;
        f.performed = c.performed != nullptr;
        f.start = c.timelineStartSeconds; f.end = c.timelineEndSeconds();
        f.movedEnd = f.performed ? c.trimEndSeconds - c.performed->end : 0.0;
        const auto limits = view.edgeLimits (blockLane, blockClip, true);
        f.more = juce::jmax (0.0, limits.getEnd() - f.end);
        const auto& lane = clips[(size_t) blockLane];
        const auto letterOf = [&] (const View::LaneClip& next)
        { return next.performed != nullptr ? letterFor (next.sourceChannel) : juce::String(); };
        if (const int partner = view.handoverPartner (blockLane, blockClip); partner >= 0) f.handsOverTo = letterOf (lane[(size_t) partner]);
        m.words = blk::describeBlock (f);
        m.wordStem = f.performed ? c.performed->stem : -1;
        const bool editable = ! c.locked && ! m.recording;
        m.canLonger = editable && f.more > 0.05;
        m.canShorter = editable && c.lengthSeconds() > m.barSeconds;
        m.canFade = editable;
        m.fadeLabel = view.endFadeSeconds (blockLane, blockClip) >= m.barSeconds * 0.25 ? "Cut the end" : "Fade the end";
        int next = -1;
        for (int i = 0; i < (int) lane.size(); ++i)
            if (i != blockClip && lane[(size_t) i].active && lane[(size_t) i].timelineStartSeconds > c.timelineStartSeconds
                && (next < 0 || lane[(size_t) i].timelineStartSeconds < lane[(size_t) next].timelineStartSeconds)) next = i;
        if (next >= 0)
        {
            const auto letter = letterOf (lane[(size_t) next]);
            m.giveLabel = letter.isNotEmpty() ? "Give to " + letter + " now" : juce::String ("Hand over now");
            m.canGive = editable && ! lane[(size_t) next].locked && limits.contains (m.position)
                     && view.edgeLimits (blockLane, next, false).contains (m.position);
        }
        if (note.isNotEmpty() && print != nullptr && print->state == State::printing) m.words.detail = note;
    }
    blocksArrange.setModel (std::move (m));
}

void MainPluginEditor::wireBlocksArrange()
{
    processorRef.setStemPrintingEnabled (true);
    auto& cb = blocksArrange.callbacks;
    auto barSeconds = [this] { return blocksArrange.getModel().barSeconds; };

    cb.onSelect = [this] (int lane, int clip)
    {
        if (clip >= kMidiBlock) { openPianoRollForClip (lane, clip - kMidiBlock); return; }
        blockLane = lane; blockClip = clip;
        refreshBlocksArrange();
    };
    cb.onDelete = [this] (int lane, int clip)
    {
        if (clip >= kMidiBlock) return;
        arrangementView.deleteClip (lane, clip);
        blockLane = blockClip = -1;
        restartArrangementIfPlaying();
        refreshBlocksArrange();
    };
    cb.onToggleRow = [this] (int lane)
    {
        arrangementView.toggleLaneMute (lane);
        restartArrangementIfPlaying();      // a row silent at the start is not in the schedule
        refreshBlocksArrange();
    };
    cb.onSeek = [this] (double seconds) { arrangementView.onSeek (seconds); refreshBlocksArrange(); };
    cb.onDragBegin = [this] (int, int) { blockDragApplied = 0.0; blockDragBefore = arrangementView.captureFullState(); };
    cb.onDrag = [this, barSeconds] (int lane, int clip, bool endEdge, double seconds, bool alone)
    {
        // Move in whole beats, counted from where the edge was: a performed cut that sat
        // on the beat stays on it.
        const double beat = barSeconds() / 4.0;
        const double wanted = std::round (seconds / beat) * beat;
        blockDragApplied += arrangementView.moveEdge (lane, clip, endEdge, wanted - blockDragApplied, ! alone);
        refreshBlocksArrange();
    };
    cb.onDragEnd = [this]
    {
        if (std::abs (blockDragApplied) < 1.0e-6) return;
        arrangementView.commitEdit (std::exchange (blockDragBefore, {}));
        restartArrangementIfPlaying();
        refreshBlocksArrange();
    };
    cb.onResize = [this, barSeconds] (double bars)
    {
        editBlock ([&] { return std::abs (arrangementView.moveEdge (blockLane, blockClip, true, bars * barSeconds(), true)) > 1.0e-6; });
    };
    cb.onFade = [this, barSeconds]
    {
        editBlock ([&]
        {
            const bool faded = arrangementView.endFadeSeconds (blockLane, blockClip) >= barSeconds() * 0.25;
            arrangementView.setEndFade (blockLane, blockClip, faded ? 0.0 : 4.0 * barSeconds());
            return true;
        });
    };
    cb.onGive = [this] { editBlock ([this] { return arrangementView.handOverAt (blockLane, blockClip, blocksArrange.getModel().position); }); };
    cb.onPlay = [this] { toggleArrangementPlayback(); refreshBlocksArrange(); };
    cb.onRecord = [this] { if (arrRecordButton.onClick) arrRecordButton.onClick(); };
    cb.onUndo = [this] { arrangementView.undo(); refreshBlocksArrange(); blocksArrange.peaksChanged(); };
    cb.onAllTracks = [this] { showArrangeDetail (true); };
    cb.onTempo = [this] { exportArrangementMixdownAtTempo(); };
    cb.onExport = [this] { exportArrangementMixdown(); };
    cb.onOffer = [this]
    {
        if (const auto* prints = processorRef.getStemPrints (arrangementView.getTakeMaster()))
            if (! arrangementView.applyStemPrints (*prints))
                recordStatus.setText ("The stems need four free tracks and their files", juce::dontSendNotification);
        refreshBlocksArrange();
    };
    cb.getPeaks = [this] (int lane, int clip, int count) { return arrangementView.clipPeaks (lane, clip, count); };
    cb.onDropFiles = [this] (const juce::StringArray& files, double seconds)
    {
        const int lane = arrangementView.addTrack (ArrangementRecorderView::TrackType::Audio);
        if (lane >= 0) arrangementView.importAudioFiles (lane, files, seconds);
        refreshBlocksArrange();
    };
    arrangementView.onThumbnailsChanged = [this] { if (blocksArrange.isVisible()) blocksArrange.peaksChanged(); };

    setupButton (arrangeBlocksButton);
    arrangeBlocksButton.setTooltip ("Back to the simple view: one row per stem");
    arrangeBlocksButton.onClick = [this] { showArrangeDetail (false); };
    addChildComponent (arrangeBlocksButton);
    addChildComponent (blocksArrange);
}
