// BLOCKS arrange wiring: builds the model from the arrangement's own clips every UI
// tick and turns each gesture into one undoable edit on them.
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"
#include "StructureAnalysis.h"

using namespace sdedit;
namespace blk = stemdeck::blocks;

namespace
{
constexpr int kMidiBlock = 100000;      // clip numbers from here up are MIDI clips: shown, edited in the piano roll
// The timeline shouts its captured lane names; this screen does not.
juce::String shownRowName (const juce::String& name)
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

void MainPluginEditor::editBlock (const juce::String& label, const std::function<bool()>& edit)
{
    auto before = arrangementView.captureFullState();
    if (! edit()) return;
    arrangementView.commitEdit (std::move (before), label);
    restartArrangementIfPlaying();
    refreshBlocksArrange();
}

bool MainPluginEditor::editClips (const juce::String& label, const std::function<bool (ArrangementRecorderView::LaneSnapshot&)>& change)
{
    auto before = arrangementView.captureFullState();
    auto after = before;
    if (! change (after)) return false;
    arrangementView.restoreSnapshot (after);
    arrangementView.commitEdit (std::move (before), label);
    restartArrangementIfPlaying();
    refreshBlocksArrange();
    return true;
}

juce::String MainPluginEditor::blockName (int lane, int clip) const
{
    const auto& clips = arrangementView.getClips();
    if (! juce::isPositiveAndBelow (lane, ArrangementRecorderView::numEditableLanes)
        || ! juce::isPositiveAndBelow (clip, (int) clips[(size_t) lane].size())) return {};
    // Counted along the row as it is shown, from the left.
    const auto& c = clips[(size_t) lane][(size_t) clip];
    int number = 1;
    for (const auto& o : clips[(size_t) lane]) if (o.active && o.timelineStartSeconds < c.timelineStartSeconds - 1.0e-9) ++number;
    return rowName (lane) + ", block " + juce::String (number);
}

void MainPluginEditor::sayBlocks (const juce::String& headline, const juce::String& detail)
{
    blockSaid = { { headline, detail, false }, juce::Time::getMillisecondCounterHiRes() + 5000.0 };
    recordStatus.setText (headline, juce::dontSendNotification);
}

// Rebuild the playback schedule so an edit is heard where the mix is now.
void MainPluginEditor::restartArrangementIfPlaying()
{
    if (! processorRef.isArrangementPlaying()) return;
    arrangementCursorSeconds = processorRef.getArrangementPositionSeconds();
    startArrangementPlayback();
}

// ── Bars ────────────────────────────────────────────────────────────────────
const blk::BarGrid& MainPluginEditor::refreshTakeGrid()
{
    bool assumed = false;
    const double bpm = arrangementPerformedBpm (assumed);
    if (const auto key = arrangementView.barGridKey (bpm); takeGrid == nullptr || key != takeGridKey)
    {
        takeGridKey = key;
        takeGrid = std::make_shared<const blk::BarGrid> (arrangementView.barGrid (bpm));
    }
    return *takeGrid;
}

// ── Handovers ───────────────────────────────────────────────────────────────
juce::String MainPluginEditor::handoverName (const ArrangementRecorderView::Handover& h) const
{ return letterFor (h.from) + " to " + letterFor (h.to); }

// Moves it, from where it stands, by whole bars or beats (the cut keeps its place in the
// bar, so what was on the beat stays on it) and says where it landed.
juce::String MainPluginEditor::moveHandoverTo (const ArrangementRecorderView::Handover& h, double wanted, blk::BarGrid::Unit unit, bool slide)
{
    const auto& grid = refreshTakeGrid();
    const auto limits = arrangementView.handoverLimits (h, slide);
    if (slide && unit == blk::BarGrid::Unit::none) unit = blk::BarGrid::Unit::beat;    // songs stay in time with each other
    double by = juce::jlimit (limits.earliest, limits.latest, wanted);
    if (unit != blk::BarGrid::Unit::none)
    {
        double n = std::round (grid.unitsBetween (h.start, h.start + wanted, unit));
        const auto at = [&] (double count) { return grid.moved (h.start, count, unit) - h.start; };
        while (n > 0.0 && at (n) > limits.latest + 1.0e-6) n -= 1.0;
        while (n < 0.0 && at (n) < limits.earliest - 1.0e-6) n += 1.0;
        by = n == 0.0 ? 0.0 : at (n);
    }
    arrangementView.moveHandover (h, by, slide);
    handoverDrag.by = by;
    auto words = std::abs (by) < 1.0e-9 ? juce::String() : grid.name (h.start + by) + ", " + grid.distance (h.start, h.start + by);
    const auto why = wanted > limits.latest + 1.0e-6 ? limits.late : wanted < limits.earliest - 1.0e-6 ? limits.early : juce::String();
    if (words.isEmpty()) return why.isNotEmpty() ? why : grid.name (h.start) + ", where it was";
    return words + (why.isNotEmpty() ? ". " + why : juce::String());
}

// ── Sections ────────────────────────────────────────────────────────────────
// Loudness per bar of the song's own stems over the stretch that was performed, read
// once on a worker, then named by the same rule as a channel's sections.
void MainPluginEditor::addSongSections (blk::ArrangeModel& m, const blk::BarGrid& grid)
{
    struct Job : juce::ThreadPoolJob
    {
        Job() : ThreadPoolJob ("sections") {}
        JobStatus runJob() override
        {
            juce::AudioFormatManager formats; formats.registerBasicFormats();
            std::vector<double> sum (edges.size() - 1, 0.0);
            juce::AudioBuffer<float> block (2, 1 << 15);
            for (const auto& file : files)
            {
                std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
                if (reader == nullptr || reader->sampleRate <= 0.0) continue;
                for (size_t b = 0; b + 1 < edges.size(); ++b)
                {
                    const auto end = juce::jmin (reader->lengthInSamples, (juce::int64) (edges[b + 1] * reader->sampleRate));
                    double total = 0.0; juce::int64 counted = 0;
                    for (auto at = (juce::int64) (edges[b] * reader->sampleRate); at < end; at += block.getNumSamples())
                    {
                        if (shouldExit()) return jobHasFinished;
                        const int n = (int) juce::jmin ((juce::int64) block.getNumSamples(), end - at);
                        if (! reader->read (&block, 0, n, at, true, true)) break;
                        for (int ch = 0; ch < 2; ++ch) { const double rms = block.getRMSLevel (ch, 0, n); total += rms * rms * n; }
                        counted += 2 * n;
                    }
                    if (counted > 0) sum[b] += total / (double) counted;       // stems add as power
                }
            }
            for (const double s : sum) result->bars.push_back ((float) std::sqrt (s));
            result->ready.store (true);
            return jobHasFinished;
        }
        std::vector<juce::File> files; std::vector<double> edges; std::shared_ptr<SongEnergy> result;
    };
    constexpr double kGroup = 4.0;                       // bars per reading: songs change in fours
    const auto* prints = processorRef.getStemPrints (arrangementView.getTakeMaster());
    const auto& clips = arrangementView.getClips();
    for (const auto& pass : arrangementView.songPasses())
    {
        const double first = std::ceil (grid.barPosition (pass.from) - 0.05);
        std::vector<double> edges;
        for (double bar = first; grid.timeAtBar (bar) < pass.until - 0.5 && edges.size() < 2000; bar += kGroup) edges.push_back (juce::jmax (0.0, grid.timeAtBar (bar)));
        edges.push_back (pass.until);
        if (edges.size() < 3) continue;
        juce::StringArray names;
        for (const auto& [lane, clip] : pass.clips) names.addIfNotAlreadyThere (clips[(size_t) lane][(size_t) clip].file.getFullPathName());
        if (prints != nullptr)                           // stems switched off all the way through have no block
            for (const auto& c : *prints)
                if (std::any_of (c.files.begin(), c.files.end(), [&] (const auto& f) { return names.contains (f.getFullPathName()); }))
                    for (const auto& f : c.files) if (f.existsAsFile()) names.addIfNotAlreadyThere (f.getFullPathName());
        names.sort (false);
        auto& known = songEnergies[names.joinIntoString ("|") + juce::String (edges.front(), 3) + " " + juce::String (pass.until, 3) + " " + takeGridKey.upToFirstOccurrenceOf ("|", false, false)];
        if (known == nullptr)
        {
            known = std::make_shared<SongEnergy>();
            auto job = std::make_unique<Job>();
            for (const auto& n : names) job->files.emplace_back (n);
            job->edges = edges; job->result = known;
            arrangementView.runInBackground (std::move (job));
        }
        if (! known->ready.load()) continue;
        const auto sections = stemdeck::sectionsFromEnergy (known->bars, 1.0);
        if (sections.size() < 2) continue;               // one even stretch says nothing
        blk::ArrangeSong song;
        song.letter = letterFor (pass.channel); song.title = pass.title; song.start = pass.start; song.end = pass.end;
        for (const auto& s : sections)
        {
            const double a = juce::jmax (pass.start, edges[(size_t) s.startBeat] + pass.shift), b = juce::jmin (pass.end, edges[(size_t) s.endBeat] + pass.shift);
            if (b - a > 0.05) song.sections.push_back ({ s.label.substring (0, 1) + s.label.substring (1).toLowerCase(), a, b, s.energy });
        }
        if (! song.sections.empty()) { song.sections.front().start = pass.start; m.songs.push_back (std::move (song)); }
    }
}

void MainPluginEditor::refreshBlocksArrange()
{
    if (! blocksArrange.isVisible()) return;
    serviceRowPitch();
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
    m.canUndo = history.canUndo() && ! takeIsRunning(); m.undoStep = history.undoLabel();
    m.canRedo = history.canRedo() && ! takeIsRunning(); m.redoStep = history.redoLabel();
    const auto& grid = refreshTakeGrid();
    m.grid = takeGrid;
    const bool stems = view.hasStemBlocks();

    auto addRow = [&] (int lane)
    {
        const auto& track = view.getTrackState (lane);
        blk::ArrangeRow row;
        row.lane = lane;
        row.on = view.laneAudible (lane);
        row.levelDb = view.getLaneGainDb (lane);
        row.pitch = view.getLanePitch (lane);
        row.pitchWhy = rowPitchWhy (lane);
        row.canPitch = row.pitchWhy.isEmpty() && ! m.recording;
        row.pitchBusy = rowPitchBusy (lane);
        row.name = shownRowName (track.name);
        for (int i = 0; i < (int) clips[(size_t) lane].size(); ++i)
        {
            const auto& c = clips[(size_t) lane][(size_t) i];
            if (! c.active) continue;
            blk::ArrangeBlock b;
            b.lane = lane; b.clip = i;
            b.start = c.timelineStartSeconds; b.end = c.timelineEndSeconds();
            b.head = c.fadeInSeconds; b.tail = c.fadeOutSeconds;
            b.title = songLabel (c.label.isNotEmpty() ? c.label : c.file.getFileNameWithoutExtension());
            if (c.performed != nullptr)
            {
                row.stem = c.performed->stem;
                b.letter = letterFor (c.sourceChannel);
                b.head = juce::jmax (b.head, c.performed->head);
                b.tail = juce::jmax (b.tail, c.performed->tail);
            }
            else if (track.type == View::TrackType::Performance)
            {
                b.letter = letterFor (lane);
                if (view.clipIsTurnedDown (lane, i)) b.title += " (not heard in this take)";
            }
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

    if (m.hasTake && stems)
    {
        if (! handoverDrag.active) blockHandovers = view.handovers();
        if (! juce::isPositiveAndBelow (handoverSelected, (int) blockHandovers.size())) handoverSelected = -1;
        for (int i = 0; i < (int) blockHandovers.size(); ++i)
        {
            const auto& h = blockHandovers[(size_t) i];
            // The list stands still under a drag; only its place moves.
            const double by = handoverDrag.active && (i == handoverSelected || (handoverDrag.slide && h.start > handoverDrag.what.start)) ? handoverDrag.by : 0.0;
            m.handovers.push_back ({ i, handoverName (h), h.start + by, h.end + by });
        }
        addSongSections (m, grid);
    }
    else { blockHandovers.clear(); handoverSelected = -1; }
    m.selectedHandover = handoverSelected;

    // ── The selected block ───────────────────────────────────────────────────
    m.emptyTitle = m.recording ? "Recording" : "Nothing recorded yet";
    m.emptyDetail = m.recording ? "Your mix lands here as blocks when you stop: press Stop Rec at the top or Stop recording below."
                                : "Go to Perform, press Record at the top, play your mix, then press Record again to stop. "
                                  "It lands here as blocks you can move, cut, pitch and export. Or press Record a take below.";
    m.words.headline = ! m.hasTake ? juce::String ("Arrange") : m.recording ? juce::String ("Recording") : juce::String ("Pick a block");
    if (m.hasTake && grid.isEstimated())
        note << (note.isEmpty() ? "" : " ") << "Bar numbers are estimated from the tempo: this mix has no clock of its own.";
    m.words.detail = note.isNotEmpty() ? note : m.hasTake ? juce::String ("Click one to change where it ends, or drag its edge.") : juce::String();
    if (handoverSelected >= 0)
    {
        const auto& h = blockHandovers[(size_t) handoverSelected];
        const auto& shown = m.handovers[(size_t) handoverSelected];
        const auto room = view.handoverLimits (h, false), slide = view.handoverLimits (h, true);
        m.words.headline = "Handover, " + shown.name;
        m.words.detail = grid.name (shown.start) + " to " + grid.name (shown.end).toLowerCase() + ". Every stem in it moves together.";
        if (! handoverDrag.active)
        {
            const bool earlier = room.earliest < -0.01, later = room.latest > 0.01;
            if (! earlier) m.words.detail << " " << room.early;
            if (! later)   m.words.detail << " " << room.late;
            m.canLonger  = ! m.recording && (later || slide.latest > 0.01);
            m.canShorter = ! m.recording && (earlier || slide.earliest < -0.01);
        }
        else m.canLonger = m.canShorter = true;
        m.longerLabel = "8 bars later"; m.shorterLabel = "8 bars earlier";
    }
    const bool valid = handoverSelected < 0 && juce::isPositiveAndBelow (blockLane, View::numEditableLanes)
                    && juce::isPositiveAndBelow (blockClip, (int) clips[(size_t) blockLane].size())
                    && clips[(size_t) blockLane][(size_t) blockClip].active;
    if (valid)
    {
        const auto& c = clips[(size_t) blockLane][(size_t) blockClip];
        m.selectedLane = blockLane; m.selectedClip = blockClip;
        blk::BlockFacts f;
        f.part = c.performed != nullptr ? blk::stemName (c.performed->stem) : view.getTrackState (blockLane).name;
        f.title = songLabel (c.label.isNotEmpty() ? c.label : c.file.getFileNameWithoutExtension());
        if (f.title == f.part) f.title.clear();
        f.barSeconds = m.barSeconds;
        f.performed = c.performed != nullptr;
        f.start = c.timelineStartSeconds; f.end = c.timelineEndSeconds();
        f.movedEnd = f.performed ? c.trimEndSeconds - c.performed->end : 0.0;
        for (const auto& s : c.toneShifts) if (s.movedEnd) f.movedEnd += s.by;    // moved with its handover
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
        const auto name = blockName (blockLane, blockClip);
        m.canDelete = editable;
        m.deleteTitle = "Delete " + name;
        m.canSplit = editable && m.position > f.start + 0.05 && m.position < f.end - 0.05;
        m.splitTip = m.canSplit ? "Split " + name + " at " + grid.name (m.position).toLowerCase()
                                : juce::String ("Move the playhead over the block to split it");
    }
    else m.splitTip = "Pick a block, then put the playhead over it to split it";
    // What the last edit did, in the past tense, for a few seconds.
    if (blockSaid.until > juce::Time::getMillisecondCounterHiRes() && blockSaid.words.headline.isNotEmpty()) m.words = blockSaid.words;
    blocksArrange.setModel (std::move (m));
}

void MainPluginEditor::wireBlocksArrange()
{
    processorRef.setStemPrintingEnabled (true);
    auto& cb = blocksArrange.callbacks;
    auto barSeconds = [this] { return blocksArrange.getModel().barSeconds; };
    using Unit = blk::BarGrid::Unit;

    cb.onSelect = [this] (int lane, int clip)
    {
        if (clip >= kMidiBlock) { openPianoRollForClip (lane, clip - kMidiBlock); return; }
        blockLane = lane; blockClip = clip; handoverSelected = -1;
        blockSaid = {};
        refreshBlocksArrange();
    };
    cb.onDelete = [this] (int lane, int clip)
    {
        if (clip >= kMidiBlock || processorRef.isMasterRecording()) return;
        const auto name = blockName (lane, clip);
        if (name.isEmpty()) return;
        blockLane = blockClip = -1;
        if (editClips ("Delete " + name.toLowerCase(), [lane, clip] (ArrangementRecorderView::LaneSnapshot& s)
            { auto& row = s.allState[(size_t) lane]; row.erase (row.begin() + clip); return true; }))
            sayBlocks (name + " deleted");
        refreshBlocksArrange();
    };
    cb.onDeleteSelected = [this] { if (blocksArrange.callbacks.onDelete) blocksArrange.callbacks.onDelete (blockLane, blockClip); };
    cb.onDeleteRow = [this] (int lane)
    {
        if (processorRef.isMasterRecording() || ! juce::isPositiveAndBelow (lane, ArrangementRecorderView::numEditableLanes)) return;
        const auto row = rowName (lane);
        if (blockLane == lane) blockLane = blockClip = -1;
        if (editClips ("Delete the " + row.toLowerCase() + " row", [lane] (ArrangementRecorderView::LaneSnapshot& s)
            { if (s.allState[(size_t) lane].empty()) return false; s.allState[(size_t) lane].clear(); return true; }))
            sayBlocks (row + " deleted");
        refreshBlocksArrange();
    };
    cb.onResetRow = [this] (int lane)
    {
        const auto row = rowName (lane);
        if (editClips ("Reset " + row.toLowerCase() + " level and pitch", [lane] (ArrangementRecorderView::LaneSnapshot& s)
            {
                if (std::abs (s.allGainDb[(size_t) lane]) < 1.0e-6f && s.allPitch[(size_t) lane] == 0) return false;
                s.allGainDb[(size_t) lane] = 0.0f; s.allPitch[(size_t) lane] = 0; return true;
            }))
        {
            processorRef.setArrangementLaneGain (lane, arrangementView.laneAudible (lane) ? 1.0f : 0.0f);
            sayBlocks (row + " back at 0 dB and its own pitch");
        }
        refreshBlocksArrange();
    };
    cb.onRowLevel = [this] (int lane, float db, int phase)
    {
        if (processorRef.isMasterRecording() || ! juce::isPositiveAndBelow (lane, ArrangementRecorderView::numEditableLanes)) return;
        if (phase == 0) { rowLevelBefore = arrangementView.captureFullState(); rowLevelFrom = arrangementView.getLaneGainDb (lane); return; }
        if (! rowLevelBefore.full) return;
        // Heard as it moves: the snapshot with the new level, no undo step yet.
        auto now = rowLevelBefore;
        now.allGainDb[(size_t) lane] = db;
        arrangementView.restoreSnapshot (now);
        processorRef.setArrangementLaneGain (lane, arrangementView.laneAudible (lane) ? arrangementView.laneGainLinear (lane) : 0.0f);
        if (phase == 2)
        {
            auto before = std::exchange (rowLevelBefore, {});
            if (std::abs (db - rowLevelFrom) < 1.0e-4f) { refreshBlocksArrange(); return; }
            const auto row = rowName (lane);
            const auto text = (db < 0.0f ? juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x92")) : db > 0.0f ? juce::String ("+") : juce::String())
                            + juce::String (std::abs (db), 1) + " dB";
            arrangementView.commitEdit (std::move (before), row + " level " + text);
            sayBlocks (row + " level " + text, "Cmd-Z brings it back.");
            restartArrangementIfPlaying();
        }
        refreshBlocksArrange();
    };
    cb.onRowPitch = [this] (int lane, int st) { if (! processorRef.isMasterRecording()) setRowPitch (lane, st); };
    cb.onSplit = [this]
    {
        const auto& clips = arrangementView.getClips();
        if (processorRef.isMasterRecording() || ! juce::isPositiveAndBelow (blockLane, ArrangementRecorderView::numEditableLanes)
            || ! juce::isPositiveAndBelow (blockClip, (int) clips[(size_t) blockLane].size())) return;
        const double at = blocksArrange.getModel().position;
        const auto& c = clips[(size_t) blockLane][(size_t) blockClip];
        if (c.locked || at <= c.timelineStartSeconds + 0.05 || at >= c.timelineEndSeconds() - 0.05)
        { sayBlocks ("Nothing split", "Move the playhead over the block to split it."); refreshBlocksArrange(); return; }
        const auto name = blockName (blockLane, blockClip);
        const auto where = refreshTakeGrid().name (at).toLowerCase();
        const int lane = blockLane, clip = blockClip;
        if (editClips ("Split " + name.toLowerCase(), [lane, clip, at] (ArrangementRecorderView::LaneSnapshot& s)
            {
                // As the full timeline splits (ArrangementRecorderView::splitClipAt), at the
                // playhead exactly: left keeps the fade in, right the fade out and the rest.
                auto& row = s.allState[(size_t) lane];
                auto& left = row[(size_t) clip];
                const double cut = left.trimStartSeconds + (at - left.timelineStartSeconds);
                auto right = left;
                const double wholeEnd = left.trimEndSeconds;
                left.trimEndSeconds = cut; left.fadeOutSeconds = 0.0;
                right.trimStartSeconds = cut; right.timelineStartSeconds = at; right.fadeInSeconds = 0.0;
                if (left.performed != nullptr)
                {
                    const auto whole = left.performed;
                    left.performed = std::make_shared<const stemdeck::stemprint::Region> (stemdeck::stemprint::sliced (*whole, left.trimStartSeconds, wholeEnd, left.trimStartSeconds, cut));
                    right.performed = std::make_shared<const stemdeck::stemprint::Region> (stemdeck::stemprint::sliced (*whole, left.trimStartSeconds, wholeEnd, cut, wholeEnd));
                }
                left.selected = right.selected = false;
                row.insert (row.begin() + clip + 1, std::move (right));
                return true;
            }))
        {
            blockLane = lane; blockClip = clip + 1;      // the right-hand piece, ready for the next edit
            sayBlocks (name + " split at " + where);
        }
        refreshBlocksArrange();
    };
    cb.onMoveBegin = [this] (int lane, int clip)
    {
        const auto& row = arrangementView.getClips()[(size_t) lane];
        if (processorRef.isMasterRecording() || ! juce::isPositiveAndBelow (clip, (int) row.size()) || row[(size_t) clip].locked) return;
        blockDragBefore = arrangementView.captureFullState();
        blockLane = lane; blockClip = clip; handoverSelected = -1; blockDragMoved = false;
        blockMoveFrom = row[(size_t) clip].timelineStartSeconds;
    };
    cb.onMove = [this] (double seconds, Unit snap) -> juce::String
    {
        if (! blockDragBefore.full) return {};
        const auto& grid = refreshTakeGrid();
        // The start lands on the lines that are drawn (beats when zoomed in, else bars).
        const double wanted = std::abs (seconds) < 1.0e-9 ? blockMoveFrom : juce::jmax (0.0, grid.snap (blockMoveFrom + seconds, snap));
        auto moved = blockDragBefore;
        moved.allState[(size_t) blockLane][(size_t) blockClip].timelineStartSeconds = wanted;
        arrangementView.restoreSnapshot (moved);
        blockDragMoved = std::abs (wanted - blockMoveFrom) > 1.0e-6;
        refreshBlocksArrange();
        return grid.name (wanted) + ", " + grid.distance (blockMoveFrom, wanted);
    };
    cb.onMoveEnd = [this] (bool cancelled)
    {
        auto before = std::exchange (blockDragBefore, {});
        if (! before.full) return;
        if (cancelled || ! blockDragMoved)
        {
            arrangementView.restoreSnapshot (before);
            if (cancelled) sayBlocks ("Move cancelled", "The block is back where it was.");
            refreshBlocksArrange();
            return;
        }
        const auto name = blockName (blockLane, blockClip);
        const auto where = refreshTakeGrid().name (arrangementView.getClips()[(size_t) blockLane][(size_t) blockClip].timelineStartSeconds);
        arrangementView.commitEdit (std::move (before), "Move " + name.toLowerCase());
        sayBlocks ("Moved " + name.upToFirstOccurrenceOf (",", false, false) + " to " + where.toLowerCase());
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
    // Every move of a drag starts again from the state it began in, so the result depends
    // on where the pointer is and not on the way there.
    cb.onDragBegin = [this] (int lane, int clip, bool endEdge)
    {
        blockDragBefore = arrangementView.captureFullState();
        blockLane = lane; blockClip = clip; handoverSelected = -1; blockDragEnd = endEdge; blockDragMoved = false;
        const auto& row = arrangementView.getClips()[(size_t) lane];
        blockDragFrom = endEdge ? row[(size_t) clip].timelineEndSeconds() : row[(size_t) clip].timelineStartSeconds;
    };
    cb.onDrag = [this] (double seconds, Unit snap, bool alone) -> juce::String
    {
        if (! blockDragBefore.full) return {};
        const auto& grid = refreshTakeGrid();
        const double wanted = std::abs (seconds) < 1.0e-9 ? blockDragFrom : juce::jmax (0.0, grid.snap (blockDragFrom + seconds, snap));
        arrangementView.restoreSnapshot (blockDragBefore);
        const double moved = arrangementView.moveEdge (blockLane, blockClip, blockDragEnd, wanted - blockDragFrom, ! alone);
        blockDragMoved = std::abs (moved) > 1.0e-6;
        refreshBlocksArrange();
        const double now = blockDragFrom + moved;
        auto words = grid.name (now) + ", " + grid.distance (blockDragFrom, now);
        if (std::abs (now - wanted) > 0.005) words << (wanted > now ? ". It cannot go later." : ". It cannot go earlier.");
        return words;
    };
    cb.onDragEnd = [this]
    {
        auto before = std::exchange (blockDragBefore, {});
        if (! blockDragMoved || ! before.full) return;
        arrangementView.commitEdit (std::move (before), blockDragEnd ? "Move block end" : "Move block start");
        restartArrangementIfPlaying();
        refreshBlocksArrange();
    };
    cb.onResize = [this] (double bars)
    {
        editBlock (bars < 0.0 ? "Shorten block" : "Lengthen block", [&]
        {
            if (! juce::isPositiveAndBelow (blockLane, ArrangementRecorderView::numEditableLanes)
                || ! juce::isPositiveAndBelow (blockClip, (int) arrangementView.getClips()[(size_t) blockLane].size())) return false;
            const double end = arrangementView.getClips()[(size_t) blockLane][(size_t) blockClip].timelineEndSeconds();
            return std::abs (arrangementView.moveEdge (blockLane, blockClip, true, refreshTakeGrid().moved (end, bars, Unit::bar) - end, true)) > 1.0e-6;
        });
    };
    cb.onSelectHandover = [this] (int index) { handoverSelected = index; blockLane = blockClip = -1; refreshBlocksArrange(); };
    cb.onHandoverBegin = [this] (int index)
    {
        if (! juce::isPositiveAndBelow (index, (int) blockHandovers.size())) return;
        handoverSelected = index; blockLane = blockClip = -1;
        blockDragBefore = arrangementView.captureFullState();
        handoverDrag = { true, blockHandovers[(size_t) index], 0.0, false };
    };
    cb.onHandoverDrag = [this] (double seconds, Unit snap, bool slide) -> juce::String
    {
        if (! handoverDrag.active || ! blockDragBefore.full) return {};
        arrangementView.restoreSnapshot (blockDragBefore);
        handoverDrag.slide = slide;
        const auto words = moveHandoverTo (handoverDrag.what, seconds, snap, slide);
        refreshBlocksArrange();
        return words;
    };
    cb.onHandoverEnd = [this]
    {
        auto before = std::exchange (blockDragBefore, {});
        const auto drag = std::exchange (handoverDrag, {});
        if (drag.active && before.full && std::abs (drag.by) > 1.0e-6)
        {
            arrangementView.commitEdit (std::move (before), "Move handover " + handoverName (drag.what));
            restartArrangementIfPlaying();
        }
        refreshBlocksArrange();
    };
    cb.onHandoverNudge = [this] (int index, double bars, bool slide)
    {
        if (! juce::isPositiveAndBelow (index, (int) blockHandovers.size())) return;
        handoverSelected = index; blockLane = blockClip = -1;
        const auto h = blockHandovers[(size_t) index];
        juce::String words;
        editBlock ("Move handover " + handoverName (h), [&]
        {
            words = moveHandoverTo (h, refreshTakeGrid().moved (h.start, bars, Unit::bar) - h.start, Unit::bar, slide);
            return std::abs (std::exchange (handoverDrag, {}).by) > 1.0e-6;
        });
        recordStatus.setText (words, juce::dontSendNotification);
        refreshBlocksArrange();
    };
    cb.onFade = [this, barSeconds]
    {
        editBlock ("Fade", [&]
        {
            const bool faded = arrangementView.endFadeSeconds (blockLane, blockClip) >= barSeconds() * 0.25;
            arrangementView.setEndFade (blockLane, blockClip, faded ? 0.0 : 4.0 * barSeconds());
            return true;
        });
    };
    cb.onGive = [this] { editBlock ("Hand over", [this] { return arrangementView.handOverAt (blockLane, blockClip, blocksArrange.getModel().position); }); };
    cb.onPlay = [this] { toggleArrangementPlayback(); refreshBlocksArrange(); };
    cb.onRecord = [this] { if (arrRecordButton.onClick) arrRecordButton.onClick(); };
    cb.onUndo = [this] { undoLastAction(); };
    cb.onRedo = [this] { redoLastAction(); };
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
