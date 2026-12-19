// BLOCKS surface wiring: builds the Blocks model from the processor every UI tick
// and routes each gesture to the same dispatched calls and parameters the
// per-channel page uses, so a move made here is captured and replays identically.
//
// Columns are CHANNELS (processor list order). Anything that touches a track deck
// is translated to the channel's permanent slot once, in modelChannel().
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"
#include "GainScale.h"
#include "MainPluginProcessorInternal.h"

using namespace sdedit;
namespace blk = stemdeck::blocks;

bool MainPluginEditor::isPerformSurfaceActive() const
{
    return ! pianoRollButton.getToggleState() && ! mixerButton.getToggleState()
        && ! sessionButton.getToggleState() && ! pianoRoll.isVisible()
        && ! libraryVisible && ! browserVisible;
}

// The board is the default. Asking for anything finer (a channel's own page, the
// master page, focus mode or Tools) swaps it for the detailed surface.
bool MainPluginEditor::wantsChannelBoard() const
{
    return isPerformSurfaceActive() && ! channelDetailOpen && ! channelPageOpen && ! masterFocused
        && ! focusMode && ! advancedVisible;
}
bool MainPluginEditor::wantsChannelPage() const
{
    return isPerformSurfaceActive() && (channelPageOpen || focusMode) && ! channelDetailOpen && ! masterFocused
        && ! advancedVisible
        && processorRef.getChannelType (focusedChannelIndex) == ChannelType::trackDeck;
}

void MainPluginEditor::goToPerform()
{
    fadeOverlay (pianoRoll, false);
    fadeOverlay (arrangementView, false);
    pianoRollButton.setToggleState (false, juce::dontSendNotification);
    fadeOverlay (mixerView, false);
    mixerButton.setToggleState (false, juce::dontSendNotification);
    setSessionVisible (false);
    if (toggleLibraryButton.getToggleState()) { toggleLibraryButton.setToggleState (false, juce::dontSendNotification); toggleLibrary(); }
    if (toggleBrowserButton.getToggleState()) { toggleBrowserButton.setToggleState (false, juce::dontSendNotification); toggleFileBrowser(); }
    resized();
}

void MainPluginEditor::showChannelBoard()
{
    channelPageOpen = channelDetailOpen = masterFocused = focusMode = advancedVisible = false;
    advancedToggle.setToggleState (false, juce::dontSendNotification);
    resized();
    repaint();
}

void MainPluginEditor::showChannelDetail (int channelIndex)
{
    if (processorRef.getChannelType (channelIndex) != ChannelType::trackDeck) { showChannelTools (channelIndex); return; }
    channelPageOpen = true;
    channelDetailOpen = masterFocused = advancedVisible = false;
    advancedToggle.setToggleState (false, juce::dontSendNotification);
    setFocusedChannel (channelIndex);
    resized();
    repaint();
}

void MainPluginEditor::showChannelTools (int channelIndex)
{
    channelDetailOpen = true;
    masterFocused = advancedVisible = false;
    advancedToggle.setToggleState (false, juce::dontSendNotification);
    trackToolsNote.clear();
    setFocusedChannel (channelIndex);
    resized();
    repaint();
}

void MainPluginEditor::layoutChannelBoard()
{
    layoutMasterPages();
    layoutTrackTools();
    layoutSourcePage();
    const bool show = wantsChannelBoard(), page = wantsChannelPage();
    // Anything but the board offers the way back to it, in the same place.
    const bool offerReturn = ! show && ! page && ! wantsMasterPage() && ! wantsToolsPage() && ! wantsTrackTools() && ! wantsSourcePage() && isPerformSurfaceActive() && ! performanceCoachBounds.isEmpty();
    channelBoardButton.setVisible (offerReturn);
    channelBoardButton.setBounds (offerReturn ? performanceCoachBounds.reduced (8, 4).removeFromLeft (118)
                                              : juce::Rectangle<int>());
    if (! page) { channelPage.setVisible (false); channelPage.setBounds ({}); }
    if (! show) { blocksView.setVisible (false); blocksView.setBounds ({}); }
    if (! show && ! page) return;
    hidePerformSurface();
    if (page)
    {
        const bool opening = ! channelPage.isVisible();
        channelPage.setBounds (getLocalBounds().withTop (headerBarBounds.getBottom()));
        channelPage.setVisible (true);
        if (opening)
        {
            refreshChannelBoard();
            pushBoardPeaks (processorRef.getChannelSlot (focusedChannelIndex));
            if (isShowing()) channelPage.grabKeyboardFocus();
        }
        return;
    }
    const bool arriving = ! blocksView.isVisible();
    blocksView.setBounds (getLocalBounds().withTop (headerBarBounds.getBottom()));
    blocksView.setVisible (true);
    if (arriving) refreshChannelBoard();
}

blk::ChannelView MainPluginEditor::modelChannel (int channel) const
{
    blk::ChannelView v;
    v.id = processorRef.getChannelId (channel);
    const auto type = processorRef.getChannelType (channel);
    const int slot = processorRef.getChannelSlot (channel);
    v.mix.isTrack = type == ChannelType::trackDeck;
    v.mix.muted = processorRef.isChannelMuted (channel);
    for (int other = 0; ! v.mix.muted && other < processorRef.getNumChannels(); ++other)     // silent because another is soloed
        v.mix.muted = processorRef.isChannelSoloed (other) && ! processorRef.isChannelSoloed (channel);
    v.mix.letter = juce::String::charToString ((juce::juce_wchar) ('A' + juce::jlimit (0, 25, slot)));

    if (! v.mix.isTrack)
    {
        v.title = processorRef.getChannelDisplayName (channel);
        v.canPlay = false;
        auto* body = processorRef.getChannelBody (channel);
        float gain = 1.0f;
        if (auto* input = dynamic_cast<InputBody*> (body))
        {
            gain = input->getInputGain();
            v.meter = juce::jlimit (0.0f, 1.0f, input->getInputPeak());
            v.stateLine = v.mix.muted ? "Muted" : input->isMonitorEnabled() ? "In the mix" : "Not in the mix";
        }
        else if (auto* keys = dynamic_cast<MidiInstrumentBody*> (body))
        {
            gain = keys->getGain();
            v.meter = juce::jlimit (0.0f, 1.0f, juce::jmax (processorRef.getChannelMeter (slot, 0), processorRef.getChannelMeter (slot, 1)));
            v.stateLine = v.mix.muted ? "Muted" : "Instrument";
        }
        else v.stateLine = v.mix.muted ? "Muted" : juce::String();
        v.levelNorm = stemdeck::gainscale::linearToControlNorm (gain);
        v.levelText = juce::String (juce::roundToInt (gain * 100.0f));
        v.mix.loaded = v.mix.playing = true;
        return v;
    }

    v.deckSlot = slot;
    const auto prefix = deckPrefix (slot);
    auto raw = [this] (const juce::String& id, float fallback)
    {
        const auto* p = processorRef.parameters().getRawParameterValue (id);
        return p != nullptr ? p->load() : fallback;
    };
    v.mix.loaded = v.canPlay = deckHasContent (slot);
    v.mix.playing = v.mix.loaded && raw (prefix + "Play", 0.0f) > 0.5f;
    v.mix.level = v.levelNorm = juce::jlimit (0.0f, 1.0f, raw (prefix + "Fader", 1.0f));
    v.levelText = juce::String (juce::roundToInt (v.levelNorm * 100.0f));
    v.title = v.mix.loaded ? juce::File (processorRef.getDeckPath (slot)).getFileNameWithoutExtension() : juce::String ("Empty");

    bool anySolo = false;
    for (int s = 0; s < blk::kNumStems; ++s)
        anySolo = (v.soloed[(size_t) s] = processorRef.isStemSoloed (slot, blk::kDisplayToProcessorStem[(size_t) s])) || anySolo;
    for (int s = 0; s < blk::kNumStems; ++s)
        v.mix.on[(size_t) s] = anySolo ? v.soloed[(size_t) s]
                                       : ! processorRef.isStemMuted (slot, blk::kDisplayToProcessorStem[(size_t) s]);
    {
        const auto [left, right] = crossfadePair();
        const int curve = juce::roundToInt (raw ("transitionCurve", 0.0f));      // as processBlock reads it
        const auto gains = stemdeck::processor_detail::crossfaderBusGains (raw ("crossfader", 0.5f), curve == 1 ? 1 : curve == 2 ? 2 : 0,
                                                                          curve == 3 || raw ("crossfaderReverse", 0.0f) > 0.5f);
        v.mix.send = slot == left ? gains.first : slot == right ? gains.second : 1.0f;
    }
    if (v.mix.loaded)
    {
        using namespace stemdeck::keymatch;
        const auto& facts = boardTracks[(size_t) slot];
        const double source = raw (prefix + "Bpm", 0.0f);
        v.trackBpm = source * deckTempoFactor (slot);
        const bool synced = raw ("beatSync", 0.0f) > 0.5f && raw (prefix + "Sync", 0.0f) > 0.5f;
        v.bpm = synced ? (double) raw ("masterBpm", 120.0f) : v.trackBpm;
        // 120 with nothing detected is the parameter's default, not a finding.
        v.bpmUnsure = facts.detectedBpm <= 1.0 && std::abs (source - 120.0) < 0.05;
        v.bpmUnsure |= facts.tempoDisputed && deckTempoInterpretation (slot) == 0 && std::abs (source - facts.detectedBpm) < 0.05;
        const float manual = raw (prefix + "Pitch", 0.0f);
        const auto key = transposed (processorRef.getDeckTrackKey (slot), processorRef.getDeckKeyMatchShift (slot) + juce::roundToInt (manual));
        v.key = key.valid() ? camelotLabel (key) : juce::String();
        // With key lock off, playing faster or slower moves the pitch off the named key.
        const double drift = synced && v.trackBpm > 1.0 && raw (prefix + "KeyLock", 1.0f) < 0.5f ? 12.0 * std::log2 (v.bpm / v.trackBpm) : 0.0;
        const bool guessed = facts.keyUnsure && juce::roundToInt (raw (prefix + "KeyTarget", 0.0f)) == 0;
        const bool between = std::abs (manual - std::round (manual)) > 0.2f, drifting = std::abs (drift) > 0.3;
        v.keyUnsure = key.valid() && (guessed || between || drifting);
        // The "?" says why, and what fixes it (shown in the key's tooltip).
        v.keyWhy = drifting ? "Playing at another speed with key lock off moves it off this key. Turn key lock on under More."
                 : between  ? "Its pitch sits between two keys. Set the pitch to whole semitones under More."
                 : guessed  ? "The key finder is not sure of this one. Listen, then click to pick the key on the wheel."
                            : juce::String();
        v.beatsPerBar = facts.grid.meter;
        v.hasBeats = facts.grid.seconds.size() > 1;
        v.grid = facts.shared; v.sections = facts.sections;
        if (const auto& d = boardDetail[(size_t) slot]; d != nullptr && d->path == processorRef.getDeckPath (slot)) v.detail = d;
        // The neural pass parks a newer grid instead of moving the beats under the user.
        v.gridWaiting = processorRef.hasWaitingDeckAnalysis (slot);
        v.gridHeldByTake = v.gridWaiting && (processorRef.isMasterRecording() || processorRef.isIntentCaptureActive());
    }
    v.positionSeconds = processorRef.getDeckPlayheadSeconds (slot);
    v.totalSeconds = processorRef.getDeckTotalSeconds (slot);

    using RS = MainPluginProcessor::StemReadinessState;
    const auto ready = processorRef.getDeckStemReadiness (slot);
    v.separated = deckHasWholeStems (slot);   // until then the blocks show the song's picture, dimmed
    const juce::String transport = v.mix.muted ? "Muted" : v.mix.playing ? "Playing" : v.positionSeconds > 0.05 ? "Paused" : "Ready";
    if (! v.mix.loaded)                                   v.stateLine = "Drop a track here";
    else if (ready.working || (ready.state == RS::buffering && ready.canPrepare))
        v.stateLine = transport + ", separating " + juce::String (juce::roundToInt (ready.progress * 100.0f)) + "%";
    else if (! ready.hasStemAudio || (! ready.canPrepare && ready.progress < 0.999f))
        v.stateLine = transport + ", quick stems";         // nothing better is coming until the user asks, if ever
    else if (ready.progress < 0.999f)                     v.stateLine = transport + ", stems not finished";
    else                                                  v.stateLine = transport;
    return v;
}

void MainPluginEditor::refreshBoardTrack (int slot)
{
    const auto prefix = deckPrefix (slot);
    juce::String stamp = processorRef.getDeckAnalysisStamp (slot);
    for (const char* id : { "Bpm", "BeatOffset", "Downbeat", "TempoInterpretation", "SyncMode", "LiveKey" })
        stamp << '|' << juce::String (processorRef.parameters().getRawParameterValue (prefix + id)->load(), 3);
    stamp << '|' << processorRef.getDeckWarpMarkerRevision (slot);
    auto& facts = boardTracks[(size_t) slot];
    if (stamp == facts.stamp) return;
    const auto analysis = processorRef.getDeckActiveAnalysis (slot);
    facts = { stamp, {}, analysis.detectedBpm, analysis.tempoDisputed(), analysis.keyLowConfidence, {}, {} };
    // The grid Line up moves by, so the message under the crossfader clears when it has.
    if (processorRef.getDeckBeatGridLines (slot).empty()) return;
    auto bars = processorRef.getDeckBarGrid (slot);
    int first = 0;   // the first beat that opens a bar, for the section marks
    for (int i = 0; i < (int) bars.count.size(); ++i)
        if (const double c = bars.count[(size_t) i]; c >= 0.0 && std::abs (c - bars.meter * std::round (c / bars.meter)) < 1.0e-6) { first = i; break; }
    facts.grid = { std::move (bars.seconds), first, bars.meter, std::move (bars.count), bars.unsteady };
    facts.shared = std::make_shared<const blk::BeatGrid> (facts.grid);
    if (const auto& d = boardDetail[(size_t) slot]; d != nullptr && d->path == processorRef.getDeckPath (slot))
        if (auto found = blk::songSections (d->power, d->binsPerSecond, facts.grid, d->seconds); ! found.empty())
            facts.sections = std::make_shared<const std::vector<blk::SongSection>> (std::move (found));
}

// A section mark was tapped. One dispatched seek, so a take holds it like any other jump.
void MainPluginEditor::jumpToSection (int slot, int section)
{
    if (! juce::isPositiveAndBelow (slot, MainPluginProcessor::numDecks)) return;
    const auto& facts = boardTracks[(size_t) slot];
    if (facts.sections == nullptr || ! juce::isPositiveAndBelow (section, (int) facts.sections->size())) return;
    const bool playing = processorRef.parameters().getRawParameterValue (deckPrefix (slot) + "Play")->load() > 0.5f;
    processorRef.seekDeckSeconds (slot, blk::sectionJump (facts.grid, (*facts.sections)[(size_t) section].start,
                                                          processorRef.getDeckPlayheadSeconds (slot), playing));
}

juce::Rectangle<int> MainPluginEditor::boardReadoutBounds (int slot, bool key) const
{
    if (channelPage.isShowing() && processorRef.getChannelSlot (focusedChannelIndex) == slot)
        return getLocalArea (&channelPage.readout (key), channelPage.readout (key).getLocalBounds());
    if (! blocksView.isShowing()) return {};
    const auto& channels = blocksView.getModel().channels;
    for (int i = 0; i < (int) channels.size(); ++i)
        if (channels[(size_t) i].deckSlot == slot)
        {
            const auto r = blocksView.readouts (i);
            if (auto* b = key ? r.key : r.tempo; b != nullptr && b->isVisible()) return getLocalArea (b, b->getLocalBounds());
        }
    return {};
}

std::pair<int, int> MainPluginEditor::crossfadePair() const
{
    const auto value = [this] (const char* id) { return juce::roundToInt (processorRef.parameters().getRawParameterValue (id)->load()); };
    const int left = value ("transitionFrom"), right = value ("transitionTo");
    return { left, right == left ? (left + 1) % ::kMaxChannels : right };      // same rule as processBlock
}

MainPluginEditor::KeyMove MainPluginEditor::planKeyMatch (bool moveRight) const
{
    using namespace stemdeck::keymatch;
    const auto [left, right] = crossfadePair();
    KeyMove k;
    k.slot = moveRight ? right : left;
    k.leader = moveRight ? left : right;
    const auto letter = [] (int slot) { return juce::String::charToString ((juce::juce_wchar) ('A' + slot)); };
    const auto L = letter (k.slot), lead = letter (k.leader);
    if (! deckHasContent (k.slot) || ! deckHasContent (k.leader))
    { k.title = "Match key: load a song on both ends of the crossfader first"; return k; }
    const auto track = processorRef.getDeckTrackKey (k.slot), other = processorRef.getDeckTrackKey (k.leader);
    if (! track.valid() || ! other.valid())
    { k.title = "Match key: the key of " + (track.valid() ? lead : L) + " is not known yet"; return k; }
    const auto pitchOf = [this] (int slot) { return juce::roundToInt (processorRef.parameters().getRawParameterValue (deckPrefix (slot) + "Pitch")->load()); };
    // What each side plays in now: its key match (if any) and its own pitch.
    const int base = processorRef.getDeckKeyMatchShift (k.slot);
    const auto now = transposed (track, base + pitchOf (k.slot));
    const auto target = transposed (other, processorRef.getDeckKeyMatchShift (k.leader) + pitchOf (k.leader));
    if (compatible (now, target))
    { k.title = "Keys already match (" + camelotLabel (now) + juce::String (juce::CharPointer_UTF8 (" \xc2\xb7 ")) + camelotLabel (target) + ")"; return k; }
    // The smallest move that lands on the same number, or one step either side.
    const int shift = shiftFor (transposed (track, base), target, Mode::harmonic);
    const auto landed = transposed (track, base + shift);
    const int move = shift - pitchOf (k.slot);
    const auto st = (move > 0 ? "+" : move < 0 ? juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x92")) : juce::String()) + juce::String (std::abs (move)) + " st";
    k.can = true;
    k.pitch = (float) shift;
    k.title = "Match key: " + L + " moves " + st + " to " + camelotLabel (landed);
    k.said = L + " pitched " + st + " to match " + lead;
    return k;
}

bool MainPluginEditor::matchKeyNow()
{
    const auto k = planKeyMatch (blocksView.getModel().crossfade.moveRight);
    if (! k.can) { blocksView.tell ({ "Match key", k.title.fromFirstOccurrenceOf ("Match key: ", false, false) }); refreshChannelBoard(); return false; }
    pushKeysStep (k.said, k.slot);
    const auto set = [this] (const juce::String& id, float value)
    { if (auto* p = processorRef.parameters().getParameter (id)) p->setValueNotifyingHost (p->convertTo0to1 (value)); };
    // A transpose at the same tempo: key lock on, whatever it was.
    set (deckPrefix (k.slot) + "KeyLock", 1.0f);
    set (deckPrefix (k.slot) + "Pitch", k.pitch);
    blocksView.tell ({ k.said, "Cmd-Z puts it back." });
    recordStatus.setText (k.said, juce::dontSendNotification);
    refreshChannelBoard();
    return true;
}

void MainPluginEditor::pickCrossfadeChannel (bool right)
{
    const auto [left, other] = crossfadePair();
    const int current = right ? other : left, opposite = right ? left : other;
    juce::PopupMenu menu;
    for (int channel = 0; channel < processorRef.getNumChannels(); ++channel)
    {
        const int slot = processorRef.getChannelSlot (channel);
        const bool track = processorRef.getChannelType (channel) == ChannelType::trackDeck;
        if (! juce::isPositiveAndBelow (slot, MainPluginProcessor::numDecks)) continue;       // the parameter holds A to H
        if (track && ! deckHasContent (slot) && slot != current) continue;
        const auto letter = juce::String::charToString ((juce::juce_wchar) ('A' + slot));
        const auto name = ! track ? processorRef.getChannelDisplayName (channel)
                        : deckHasContent (slot) ? juce::File (processorRef.getDeckPath (slot)).getFileNameWithoutExtension() : juce::String ("Empty");
        menu.addItem (slot + 1, letter + "  " + name + (slot == opposite ? "  (trade ends)" : ""), true, slot == current);
    }
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (blocksView.crossfadeEnd (right)),
        [safe = juce::Component::SafePointer<MainPluginEditor> (this), right, current, opposite] (int chosen)
        {
            if (safe == nullptr || chosen <= 0 || chosen - 1 == current) return;
            auto set = [&] (bool rightEnd, int slot)
            {
                if (auto* p = safe->processorRef.parameters().getParameter (rightEnd ? "transitionTo" : "transitionFrom"))
                    p->setValueNotifyingHost (p->convertTo0to1 ((float) slot));
            };
            if (chosen - 1 == opposite) set (! right, current);
            set (right, chosen - 1);
            safe->refreshChannelBoard();
        });
}

void MainPluginEditor::refreshChannelBoard()
{
    // Overlays fade out over a few frames; the board arrives when they are done.
    if (wantsChannelBoard() != blocksView.isVisible()) { resized(); repaint(); }
    if (wantsChannelPage() != channelPage.isVisible()) { resized(); repaint(); }
    if (! blocksView.isVisible() && ! channelPage.isVisible() && ! mixerView.isVisible()) return;
    blk::Model m;
    boardChannels.clear();
    for (int channel = 0; channel < processorRef.getNumChannels(); ++channel)
    {
        const int slot = processorRef.getChannelSlot (channel);
        // Untouched compatibility decks are not musical sources (see isDeckPresented);
        // the board's open slot already says "drop a track here" for all of them.
        if (processorRef.getChannelType (channel) == ChannelType::trackDeck && ! deckHasContent (slot)) continue;
        if (channel == focusedChannelIndex) m.selected = (int) m.channels.size();
        if (processorRef.getChannelType (channel) == ChannelType::trackDeck && juce::isPositiveAndBelow (slot, MainPluginProcessor::numDecks))
            refreshBoardTrack (slot);
        m.channels.push_back (modelChannel (channel));
        boardChannels.push_back (channel);
    }
    if (m.selected < 0 && ! m.channels.empty()) m.selected = 0;
    if (m.selected >= 0)
        if (const int slot = m.channels[(size_t) m.selected].deckSlot; slot >= 0)
        {
            const auto prefix = deckPrefix (slot);
            if (auto* filter = processorRef.parameters().getParameter (prefix + "Filter")) m.filterNorm = filter->getValue();
            if (auto* echo = processorRef.parameters().getRawParameterValue (prefix + "EchoMix")) m.echoOn = echo->load() > 0.02f;
            m.loopOn = processorRef.isDeckLoopActive (slot);
        }
    {
        // A key only clashes with something: compare each track with the others being heard.
        using namespace stemdeck::keymatch;
        std::vector<Key> keys;
        for (const auto& c : m.channels)
            keys.push_back (c.deckSlot >= 0 && c.key.isNotEmpty()
                ? transposed (processorRef.getDeckTrackKey (c.deckSlot), processorRef.getDeckKeyMatchShift (c.deckSlot)
                              + juce::roundToInt (processorRef.parameters().getRawParameterValue (deckPrefix (c.deckSlot) + "Pitch")->load())) : Key());
        for (size_t i = 0; i < keys.size(); ++i)
            for (size_t j = 0; j < keys.size() && m.channels[i].clashesWith.isEmpty(); ++j)
                if (i != j && keys[i].valid() && keys[j].valid() && m.channels[j].mix.heard() && ! compatible (keys[i], keys[j]))
                    m.channels[i].clashesWith = m.channels[j].mix.letter;

        const auto [left, right] = crossfadePair();
        m.crossfade.value = processorRef.parameters().getRawParameterValue ("crossfader")->load();
        blk::BeatSide sides[2];
        float loud[2] {};
        for (int end = 0; end < 2; ++end)
        {
            const int slot = end == 0 ? left : right;
            (end == 0 ? m.crossfade.left : m.crossfade.right) = sides[end].letter = juce::String::charToString ((juce::juce_wchar) ('A' + slot));
            for (const auto& c : m.channels)
                if (c.deckSlot == slot)
                {
                    sides[end].playing = c.mix.playing; sides[end].bpm = c.bpm; sides[end].meter = c.beatsPerBar;
                    loud[end] = c.mix.level * c.mix.send;
                    sides[end].now = blk::beatAt (boardTracks[(size_t) slot].grid, c.positionSeconds);
                }
        }
        m.crossfade.match = blk::describeBeatMatch (sides[0], sides[1]);
        m.crossfade.moveRight = loud[1] <= loud[0] + 0.01f;
        const auto plan = planKeyMatch (m.crossfade.moveRight);
        m.crossfade.keys = { plan.can, plan.title };
    }
    m.masterPeak = { processorRef.getMasterPeak (0), processorRef.getMasterPeak (1) };
    m.lufs = processorRef.getLiveMomentaryLufs();
    m.calm = cpuPressureMode;
    blocksView.setModel (std::move (m));
    if (channelPage.isVisible()) refreshChannelPage();
}

void MainPluginEditor::pushBoardPeaks (int slot)
{
    const auto* region = juce::isPositiveAndBelow (slot, MainPluginProcessor::numDecks) ? deckWaveRegions[(size_t) slot].get() : nullptr;
    if (region == nullptr) return;
    if (processorRef.getChannelSlot (focusedChannelIndex) == slot)
        for (int s = 0; s < blk::kNumStems; ++s) channelPage.setStemPeaks (s, region->getStemPeaks (s));
    const auto& channels = blocksView.getModel().channels;
    for (int column = 0; column < (int) channels.size(); ++column)
        if (channels[(size_t) column].deckSlot == slot)
            for (int s = 0; s < blk::kNumStems; ++s)
                blocksView.setStemPeaks (column, s, region->getStemPeaks (s));
}

// The page shows the focused channel, which is also the board's selected one, so it
// borrows the board's callbacks for everything the board can already do.
void MainPluginEditor::refreshChannelPage()
{
    using Page = blk::BlocksChannelView;
    const auto& board = blocksView.getModel();
    const int slot = processorRef.getChannelSlot (focusedChannelIndex);
    const auto found = std::find_if (board.channels.begin(), board.channels.end(), [slot] (const auto& c) { return c.deckSlot == slot; });
    if (found == board.channels.end()) { showChannelBoard(); return; }
    const auto prefix = deckPrefix (slot);
    auto norm = [&] (const juce::String& id) { auto* p = processorRef.parameters().getParameter (prefix + id); return p != nullptr ? p->getValue() : 0.0f; };
    auto raw  = [&] (const juce::String& id) { return processorRef.parameters().getRawParameterValue (prefix + id)->load(); };
    Page::Facts f;
    for (int k = 0; k < blk::kNumStems; ++k)
    {
        const auto id = "Stem" + juce::String (DeckPlayer::stemLaneId (blk::kDisplayToProcessorStem[(size_t) k] + DeckPlayer::drumsStem)) + "Gain";
        f.stemNorm[(size_t) k] = norm (id);
        f.stemText[(size_t) k] = juce::String (juce::roundToInt (raw (id)));
    }
    static constexpr const char* ids[] { "Low", "Mid", "High", "Filter", "Pitch", "EchoMix", "RevMix" };
    for (int t = 0; t < Page::numTones; ++t)
    {
        f.tone[(size_t) t] = norm (ids[t]);
        const float v = raw (ids[t]);
        f.toneText[(size_t) t] = t <= Page::high ? stemdeck::gainscale::eqTextFromDb (v)
            : t == Page::filter ? (std::abs (v) < 0.02f ? juce::String ("Open") : v < 0.0f ? juce::String ("Lows") : juce::String ("Highs"))
            : t == Page::pitch  ? (std::abs (v) < 0.05f ? juce::String ("0") : (v > 0.0f ? "+" : "") + juce::String (v, 1))
                                : (v < 0.005f ? juce::String ("Off") : juce::String (juce::roundToInt (v * 100.0f)));
    }
    for (int c = 0; c < Page::kCues; ++c) f.cues[(size_t) c] = processorRef.getHotCue (slot, c);
    f.loopBeats = processorRef.isDeckLoopActive (slot) ? stripLoopBeats[(size_t) slot] : 0.0;
    f.synced = raw ("Sync") > 0.5f; f.keyLocked = raw ("KeyLock") > 0.5f;
    channelPage.setModel (*found, f, true);
}

void MainPluginEditor::wireChannelPage()
{
    using Page = blk::BlocksChannelView;
    auto& cb = channelPage.callbacks;
    auto slot = [this] { return processorRef.getChannelSlot (focusedChannelIndex); };
    auto column = [this] { return (int) (std::find (boardChannels.begin(), boardChannels.end(), focusedChannelIndex) - boardChannels.begin()); };
    auto set = [this, slot] (const juce::String& id, float norm)
    { if (auto* p = processorRef.parameters().getParameter (deckPrefix (slot()) + id)) p->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, norm)); };
    auto flip = [this, slot, set] (const char* id)
    { set (id, processorRef.parameters().getRawParameterValue (deckPrefix (slot()) + id)->load() > 0.5f ? 0.0f : 1.0f); refreshChannelBoard(); };
    cb.onBack     = [this] { showChannelBoard(); };
    cb.onAllTools = [this] { showChannelTools (focusedChannelIndex); };
    cb.onPlay     = [this, column] { blocksView.callbacks.onTogglePlay (column()); };
    cb.onTempo    = [this, slot] { showTempoPanel (slot()); };
    cb.onKey      = [this, slot] { showCamelotWheel (slot()); };
    cb.onSeek     = [this, column] (float n) { blocksView.callbacks.onSeek (column(), n); };
    cb.onSwitchStem = [this, column] (int stem, bool solo) { blocksView.callbacks.onSwitchStem (column(), stem, solo); };
    cb.onStemLevel  = [set] (int stem, float n)
    { set ("Stem" + juce::String (DeckPlayer::stemLaneId (blk::kDisplayToProcessorStem[(size_t) stem] + DeckPlayer::drumsStem)) + "Gain", n); };
    cb.onTone = [set] (Page::Tone t, float n)
    {
        static constexpr const char* ids[] { "Low", "Mid", "High", "Filter", "Pitch", "EchoMix", "RevMix" };
        set (ids[t], n);
    };
    cb.onCue = [this, slot] (int cue, juce::ModifierKeys mods) { handleHotCuePress (slot(), cue, mods); refreshChannelBoard(); };
    cb.onLoop = [this, slot] (int beats)
    {
        const int s = slot();
        if (deckStrips[(size_t) s] == nullptr || ! deckStrips[(size_t) s]->callbacks.onLoopToggle) return;
        const bool same = processorRef.isDeckLoopActive (s) && std::abs (stripLoopBeats[(size_t) s] - beats) < 1.0e-6;
        if (processorRef.isDeckLoopActive (s)) processorRef.setDeckLoopActive (s, false);
        stripLoopBeats[(size_t) s] = beats;
        if (! same) deckStrips[(size_t) s]->callbacks.onLoopToggle();      // the lit size again = stop looping
        refreshChannelBoard();
    };
    cb.onSection = [this, slot] (int section) { jumpToSection (slot(), section); };
    cb.onLoopOff = [this, slot] { processorRef.setDeckLoopActive (slot(), false); refreshChannelBoard(); };
    cb.onToggleSync = [flip] { flip ("Sync"); };
    cb.onToggleKeyLock = [flip] { flip ("KeyLock"); };
    cb.readPosition = [this, slot] { return processorRef.getDeckPlayheadSeconds (slot()); };
    cb.readBeat = [this, slot] { return blk::beatAt (boardTracks[(size_t) juce::jlimit (0, MainPluginProcessor::numDecks - 1, slot())].grid, processorRef.getDeckPlayheadSeconds (slot())); };
    addChildComponent (channelPage);
}

void MainPluginEditor::refreshMixer()
{
    refreshChannelBoard();                        // one model, two screens
    const auto& board = blocksView.getModel();
    std::vector<MixerView::Strip> strips;
    for (int i = 0; i < (int) board.channels.size() && i < (int) boardChannels.size(); ++i)
    {
        MixerView::Strip s;
        const int channel = boardChannels[(size_t) i], slot = board.channels[(size_t) i].deckSlot;
        s.muted = processorRef.isChannelMuted (channel);
        s.solo = processorRef.isChannelSoloed (channel);
        using Mixer = MixerView;
        auto tone = [&s] (Mixer::Tone t, float norm, const juce::String& text) { s.tone[(size_t) t] = norm; s.toneText[(size_t) t] = text; };
        auto filterWords = [] (float norm) { return std::abs (norm - 0.5f) < 0.01f ? juce::String ("Open") : norm < 0.5f ? juce::String ("Lows") : juce::String ("Highs"); };
        if (slot >= 0)
        {
            auto read = [this] (const juce::String& id) { auto* p = processorRef.parameters().getParameter (id); return p != nullptr ? p->getValue() : 0.0f; };
            for (int k = 0; k < blk::kNumStems; ++k)
            {
                const auto id = deckPrefix (slot) + "Stem" + DeckPlayer::stemLaneId (blk::kDisplayToProcessorStem[(size_t) k] + DeckPlayer::drumsStem) + "Gain";
                s.stemNorm[(size_t) k] = read (id);
                s.stemText[(size_t) k] = juce::String (juce::roundToInt (processorRef.parameters().getRawParameterValue (id)->load()));
            }
            const auto gain = deckPrefix (slot) + "Volume";
            s.gainNorm = read (gain);
            s.gainText = stemdeck::gainscale::percentTextFromDb (processorRef.parameters().getRawParameterValue (gain)->load());
            for (const auto& [t, id] : { std::pair { Mixer::high, "High" }, std::pair { Mixer::mid, "Mid" }, std::pair { Mixer::low, "Low" } })
                tone (t, read (deckPrefix (slot) + id), stemdeck::gainscale::eqTextFromDb (processorRef.parameters().getRawParameterValue (deckPrefix (slot) + id)->load()));
            const float f = read (deckPrefix (slot) + "Filter");
            tone (Mixer::filter, f, filterWords (f));
        }
        else
        {
            auto show = [&] (const auto& body)
            {
                for (const auto& [t, db] : { std::pair { Mixer::high, body.getHighDb() }, std::pair { Mixer::mid, body.getMidDb() }, std::pair { Mixer::low, body.getLowDb() } })
                    tone (t, stemdeck::gainscale::bipolarDbToNorm (db, -24.0f, stemdeck::gainscale::kMaxDb), stemdeck::gainscale::eqTextFromDb (db));
                tone (Mixer::filter, body.getFilter(), filterWords (body.getFilter()));
            };
            auto* body = processorRef.getChannelBody (channel);
            if (auto* input = dynamic_cast<InputBody*> (body))              show (*input);
            else if (auto* keys = dynamic_cast<MidiInstrumentBody*> (body)) show (*keys);
        }
        strips.push_back (std::move (s));
    }
    mixerView.setModel (board, std::move (strips));
}

void MainPluginEditor::wireMixer()
{
    auto& cb = mixerView.callbacks;
    auto channelOf = [this] (int strip) { return juce::isPositiveAndBelow (strip, (int) boardChannels.size()) ? boardChannels[(size_t) strip] : -1; };
    auto deckParam = [this] (int strip, const juce::String& id, float norm)
    {
        const auto& channels = blocksView.getModel().channels;
        const int slot = juce::isPositiveAndBelow (strip, (int) channels.size()) ? channels[(size_t) strip].deckSlot : -1;
        if (slot < 0) return;
        if (auto* p = processorRef.parameters().getParameter (deckPrefix (slot) + id)) p->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, norm));
    };
    cb.onLevel = [this] (int strip, float norm) { if (blocksView.callbacks.onLevel) blocksView.callbacks.onLevel (strip, norm); };
    // Tracks move their captured parameters, inputs and instruments their dispatched
    // setters: either way the move is in the take.
    cb.onTone = [this, deckParam, channelOf] (int strip, MixerView::Tone t, float norm)
    {
        const auto& channels = blocksView.getModel().channels;
        if (! juce::isPositiveAndBelow (strip, (int) channels.size())) return;
        static constexpr const char* ids[] { "High", "Mid", "Low", "Filter" };
        if (channels[(size_t) strip].deckSlot >= 0) { deckParam (strip, ids[t], norm); return; }
        const int c = channelOf (strip);
        if (c < 0) return;
        if (t == MixerView::filter) processorRef.setInputFilterDispatched (c, norm);
        else processorRef.setInputEqDispatched (c, t == MixerView::low ? 0 : t == MixerView::mid ? 1 : 2,
                                                stemdeck::gainscale::normToBipolarDb (norm, -24.0f, stemdeck::gainscale::kMaxDb));
    };
    cb.readMeter  = [this] (int strip) { return blocksView.callbacks.readMeter ? blocksView.callbacks.readMeter (strip) : std::array<float, 2> {}; };
    cb.readMaster = [this] { return std::array<float, 2> { processorRef.getMasterPeak (0), processorRef.getMasterPeak (1) }; };
    cb.onGain  = [deckParam] (int strip, float norm) { deckParam (strip, "Volume", norm); };
    cb.onStemLevel = [deckParam] (int strip, int stem, float norm)
    { deckParam (strip, "Stem" + juce::String (DeckPlayer::stemLaneId (blk::kDisplayToProcessorStem[(size_t) stem] + DeckPlayer::drumsStem)) + "Gain", norm); };
    cb.onMute = [this, channelOf] (int strip) { if (const int c = channelOf (strip); c >= 0) { processorRef.toggleChannelMute (c); refreshMixer(); } };
    cb.onSolo = [this, channelOf] (int strip) { if (const int c = channelOf (strip); c >= 0) { processorRef.toggleChannelSolo (c); refreshMixer(); } };
    cb.onClose = [this] { fadeOverlay (mixerView, false); mixerButton.setToggleState (false, juce::dontSendNotification); };
    cb.onOpenMaster = [this]
    {
        if (mixerView.callbacks.onClose) mixerView.callbacks.onClose();
        if (blocksView.callbacks.onOpenMaster) blocksView.callbacks.onOpenMaster();
    };
}

void MainPluginEditor::wireChannelBoard()
{
    auto& cb = blocksView.callbacks;
    auto slotOf = [this] (int column) -> int
    {
        const auto& channels = blocksView.getModel().channels;
        return juce::isPositiveAndBelow (column, (int) channels.size()) ? channels[(size_t) column].deckSlot : -1;
    };
    auto channelOf = [this] (int column) -> int
    {
        return juce::isPositiveAndBelow (column, (int) boardChannels.size()) ? boardChannels[(size_t) column] : -1;
    };
    auto selectedSlot = [this, slotOf] { return slotOf (blocksView.getModel().selected); };
    auto setParam = [this] (const juce::String& id, float norm)
    {
        if (auto* p = processorRef.parameters().getParameter (id)) p->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, norm));
    };

    cb.onSelect = [this, channelOf] (int column) { if (const int c = channelOf (column); c >= 0) setFocusedChannel (c); refreshChannelBoard(); };
    cb.onMore   = [this, channelOf] (int column) { if (const int c = channelOf (column); c >= 0) showChannelDetail (c); };
    cb.onTogglePlay = [this, slotOf, channelOf, setParam] (int column)
    {
        const int slot = slotOf (column);
        if (slot < 0) return;
        const bool playing = blocksView.getModel().channels[(size_t) column].mix.playing;
        setParam (deckPrefix (slot) + "Play", playing ? 0.0f : 1.0f);
        setFocusedChannel (channelOf (column));
        refreshChannelBoard();
    };
    cb.onSwitchStem = [this, slotOf] (int column, int stem, bool solo)
    {
        const int slot = slotOf (column);
        if (slot < 0) return;
        const int lane = blk::kDisplayToProcessorStem[(size_t) stem];
        bool anySolo = false;
        for (int s = 0; s < blk::kNumStems; ++s) anySolo = anySolo || processorRef.isStemSoloed (slot, s);
        if (solo) processorRef.setStemSoloedDispatched (slot, lane, ! processorRef.isStemSoloed (slot, lane));
        else if (anySolo)
        {
            // A plain click while one stem is alone means "bring this one in (or
            // out) too": turn what is heard into switches, then leave solo.
            for (int s = 0; s < blk::kNumStems; ++s)
            {
                const bool heard = processorRef.isStemSoloed (slot, s);
                const bool want = s == lane ? ! heard : heard;
                processorRef.setStemMutedDispatched (slot, s, ! want);
            }
            for (int s = 0; s < blk::kNumStems; ++s)
                if (processorRef.isStemSoloed (slot, s)) processorRef.setStemSoloedDispatched (slot, s, false);
        }
        else processorRef.setStemMutedDispatched (slot, lane, ! processorRef.isStemMuted (slot, lane));
        refreshChannelBoard();
    };
    cb.onSwapStems = [this, slotOf] (int a, int b)
    {
        const int slotA = slotOf (a), slotB = slotOf (b);
        if (slotA < 0 || slotB < 0) return;
        const auto onA = blocksView.getModel().channels[(size_t) a].mix.on;
        const auto onB = blocksView.getModel().channels[(size_t) b].mix.on;
        for (const int slot : { slotA, slotB })
            for (int s = 0; s < blk::kNumStems; ++s)
                if (processorRef.isStemSoloed (slot, s)) processorRef.setStemSoloedDispatched (slot, s, false);
        for (int s = 0; s < blk::kNumStems; ++s)
        {
            const int lane = blk::kDisplayToProcessorStem[(size_t) s];
            processorRef.setStemMutedDispatched (slotA, lane, ! onB[(size_t) s]);
            processorRef.setStemMutedDispatched (slotB, lane, ! onA[(size_t) s]);
        }
        refreshChannelBoard();
    };
    cb.onLevel = [this, slotOf, channelOf, setParam] (int column, float norm)
    {
        if (const int slot = slotOf (column); slot >= 0) { setParam (deckPrefix (slot) + "Fader", norm); return; }
        const int channel = channelOf (column);
        if (channel < 0) return;
        const float gain = stemdeck::gainscale::controlNormToLinear (norm);
        auto* body = processorRef.getChannelBody (channel);
        if (dynamic_cast<InputBody*> (body) != nullptr)               processorRef.setInputGainDispatched (channel, gain);
        else if (dynamic_cast<MidiInstrumentBody*> (body) != nullptr) processorRef.setInstGainDispatched (channel, gain);
    };
    cb.onSeek = [this, slotOf] (int column, float norm)
    {
        const int slot = slotOf (column);
        if (const double total = processorRef.getDeckTotalSeconds (slot); slot >= 0 && total > 0.0)
            processorRef.seekDeckSeconds (slot, norm * total);
    };
    cb.onFilter = [selectedSlot, setParam] (float norm)
    {
        if (const int slot = selectedSlot(); slot >= 0) setParam (deckPrefix (slot) + "Filter", norm);
    };
    cb.onToggleLoop = [this, selectedSlot]
    {
        const int slot = selectedSlot();
        if (slot < 0 || deckStrips[(size_t) slot] == nullptr) return;
        if (! processorRef.isDeckLoopActive (slot)) stripLoopBeats[(size_t) slot] = 8.0;
        if (deckStrips[(size_t) slot]->callbacks.onLoopToggle) deckStrips[(size_t) slot]->callbacks.onLoopToggle();
        refreshChannelBoard();
    };
    cb.onToggleEcho = [this, selectedSlot]
    {
        const int slot = selectedSlot();
        if (slot >= 0 && deckStrips[(size_t) slot] != nullptr && deckStrips[(size_t) slot]->callbacks.onToggleFx)
            deckStrips[(size_t) slot]->callbacks.onToggleFx (0);
        refreshChannelBoard();
    };
    cb.onTempo = [this, slotOf, channelOf] (int column)
    {
        if (const int slot = slotOf (column); slot >= 0) { setFocusedChannel (channelOf (column)); showTempoPanel (slot); }
    };
    cb.onKey = [this, slotOf, channelOf] (int column)
    {
        if (const int slot = slotOf (column); slot >= 0) { setFocusedChannel (channelOf (column)); showCamelotWheel (slot); }
    };
    cb.onApplyGrid = [this, slotOf] (int column)
    {
        const int slot = slotOf (column);
        return slot >= 0 && processorRef.applyWaitingDeckAnalysis (slot);   // refused while a take runs
    };
    cb.onCrossfade = [setParam] (float norm) { setParam ("crossfader", norm); };
    cb.onLineUp = [this]
    {
        const auto [left, right] = crossfadePair();
        const bool moveRight = blocksView.getModel().crossfade.moveRight;
        processorRef.matchDecksToLeader (moveRight ? left : right, 4, moveRight ? right : left);
        refreshChannelBoard();
    };
    cb.onMatchKey = [this] { matchKeyNow(); };
    cb.onPickCrossfade = [this] (bool right) { pickCrossfadeChannel (right); };
    cb.readBeat = [this, slotOf] (int column) -> blk::BeatNow
    {
        const int slot = slotOf (column);
        return slot >= 0 ? blk::beatAt (boardTracks[(size_t) slot].grid, processorRef.getDeckPlayheadSeconds (slot)) : blk::BeatNow();
    };
    cb.readPosition = [this, slotOf] (int column) { const int slot = slotOf (column); return slot >= 0 ? processorRef.getDeckPlayheadSeconds (slot) : 0.0; };
    cb.readMeter = [this, channelOf] (int column) -> std::array<float, 2>
    {
        const int slot = processorRef.getChannelSlot (channelOf (column));
        if (! audioCallbackHealthy) return {};                // a stopped device leaves its last level behind
        return { processorRef.getChannelMeter (slot, 0), processorRef.getChannelMeter (slot, 1) };
    };
    cb.readMaster = [this]() -> std::array<float, 2> { return { processorRef.getMasterPeak (0), processorRef.getMasterPeak (1) }; };
    cb.onMove = [this, slotOf] (int column, double seconds) { if (const int slot = slotOf (column); slot >= 0) processorRef.seekDeckSeconds (slot, seconds); };
    cb.onSection = [this, slotOf] (int column, int section) { jumpToSection (slotOf (column), section); };
    cb.onDropFile = [this, slotOf] (int column, const juce::File& file)
    {
        const int slot = column >= 0 ? slotOf (column) : firstHiddenEmptyDeck();
        if (slot < 0) { showAddChannelMenu (&blocksView); return; }
        setFocusedDeck (slot);
        requestDeckLoad (slot, file);
    };
    cb.onAddChannel = [this] { showAddChannelMenu (&blocksView); };
    cb.onOpenMaster = [this] { setMasterDetailVisible (true, false); };
    blocksView.onColumnsRebuilt = [this] { for (int slot = 0; slot < MainPluginProcessor::numDecks; ++slot) pushBoardPeaks (slot); };

    channelBoardButton.setTooltip ("Back to all channels");
    setupButton (channelBoardButton);
    channelBoardButton.onClick = [this] { showChannelBoard(); };
    addChildComponent (channelBoardButton);
    addChildComponent (blocksView);
    wireChannelPage();
    wireMasterPages();
    wireTrackTools();
    wireSourcePage();
}
