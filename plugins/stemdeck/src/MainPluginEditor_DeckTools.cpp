// MainPluginEditor — deck tool tabs: FX targets, hot cues, loops, slip, macros, follow actions, Camelot.
// Split out of MainPluginEditor.cpp (2026-12-05) so no single editor file
// carries every surface. Members are declared in MainPluginEditor.h.
#include "MainPluginEditor.h"
#include "ChannelNaming.h"
#include "PlatformSupport.h"
#include "MainPluginEditorInternal.h"
#include "LayoutStack.h"
#include "StructureAnalysis.h"
#include "KeyChroma.h"
#include "ShortcutCapturePanel.h"
#if JucePlugin_Build_Standalone
 #include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

using namespace sdedit;

void MainPluginEditor::setupToolTabs (int deckIndex)
{
    static const char* const kLabels[] = { "Cues", "Loop", "Effects", "Sync", "Stems" };
    static const char* const kTips[] = {
        "CUES - hot cues (1-8) + Intro End / Outro Start markers",
        "LOOP - loop in/out, halve/double, slip, beat-roll and beat-jump",
        "FX - this channel's echo/macro + per-stem filter, send and pitch",
        "SYNC - source BPM, beat-grid offset, tempo/sync mode, key match",
        "STEMS - load or separate stems and extract playable MIDI" };
    auto& dc = deckControls[(size_t) deckIndex];
    for (int t = 0; t < DeckControls::NumToolTabs; ++t)
    {
        auto& btn = dc.toolTabs[(size_t) t];
        btn.setButtonText (kLabels[t]);
        setupButton (btn);
        btn.setTooltip (kTips[t]);
        // Reference §3: these are segments of ONE control, not five buttons. The
        // LookAndFeel's segTab branch draws the active chip; text carries the state
        // (fg-primary active / fg-tertiary inactive) rather than an accent fill.
        btn.getProperties().set ("segTab", true);
        btn.setColour (juce::TextButton::textColourOnId,  stemdeck::tokens::c (stemdeck::tokens::fgPrimary));
        btn.setColour (juce::TextButton::textColourOffId, stemdeck::tokens::c (stemdeck::tokens::fgTertiary));
        btn.onClick = [this, deckIndex, t] { setDeckToolTab (deckIndex, t); };
        addAndMakeVisible (btn);
    }
    int restoredTab = DeckControls::TabCue;
    for (int channel = 0; channel < processorRef.getNumChannels(); ++channel)
        if (processorRef.getChannelType (channel) == ChannelType::trackDeck
            && processorRef.getChannelSlot (channel) == deckIndex)
        {
            restoredTab = juce::jlimit (0, (int) DeckControls::NumToolTabs - 1,
                                        processorRef.getChannelEditorPage (channel));
            break;
        }
    setDeckToolTab (deckIndex, restoredTab);
}

void MainPluginEditor::selectDeckToolTab (int deckIndex, int tab)
{
    if (juce::isPositiveAndBelow (deckIndex, (int) deckControls.size())
        && juce::isPositiveAndBelow (tab, (int) DeckControls::NumToolTabs))
        setDeckToolTab (deckIndex, tab);
}

// Rebuild every audible insert destination from stable channel slots. Selection is
// preserved by chain identity inside FxTargetModel, independent of deck focus.
void MainPluginEditor::refreshFxScopes()
{
    juce::StringArray names;
    juce::Array<int>  chains;
    juce::Array<int>  kinds;

    auto add = [&] (juce::String name, HostGraph::Chain chain,
                    stemdeck::SattariFxRack::TargetKind kind)
    {
        const int numeric = (int) chain;
        if (chains.contains (numeric)) return;
        names.add (std::move (name));
        chains.add (numeric);
        kinds.add ((int) kind);
    };

    add ("Whole mix", HostGraph::Chain::master,
         stemdeck::SattariFxRack::TargetKind::master);
    add ("Microphone", HostGraph::Chain::mic,
         stemdeck::SattariFxRack::TargetKind::channel);

    for (int i = 0; i < processorRef.getNumChannels(); ++i)
    {
        const int slot = processorRef.getChannelSlot (i);
        if (! juce::isPositiveAndBelow (slot, HostGraph::kNumChannelChains)) continue;
        const auto letter = juce::String::charToString ((juce_wchar) ('A' + slot));
        auto channelName = processorRef.getChannelDisplayName (i).trim();
        if (channelName.isEmpty()) channelName = "Channel " + letter;
        add ("Channel " + letter + ", " + channelName,
             HostGraph::channelChain (slot), stemdeck::SattariFxRack::TargetKind::channel);
    }

    static const char* const stemNames[4] = { "Drums", "Bass", "Other", "Vocals" };
    for (int i = 0; i < processorRef.getNumChannels(); ++i)
    {
        const int slot = processorRef.getChannelSlot (i);
        if (processorRef.getChannelType (i) != ChannelType::trackDeck
            || ! juce::isPositiveAndBelow (slot, HostGraph::kNumDecks)) continue;
        const auto letter = juce::String::charToString ((juce_wchar) ('A' + slot));
        for (int stem = 0; stem < HostGraph::kNumStemsPerDeck; ++stem)
            add ("Channel " + letter + ", " + stemNames[stem],
                 HostGraph::stemChain (slot, stem), stemdeck::SattariFxRack::TargetKind::stem);
    }

    fxRack.setTargets (names, chains, kinds);
}

void MainPluginEditor::showFxTargetMenu (int targetKind)
{
    constexpr int masterId = 1, micId = 2, channelBase = 100, stemBase = 1000;
    const int selectedChain = fxRack.currentChainIndex();
    juce::PopupMenu menu;

    if (targetKind < 0 || targetKind == (int) stemdeck::SattariFxRack::TargetKind::master)
    {
        menu.addSectionHeader ("Whole mix");
        menu.addItem (masterId, "Whole mix: every channel goes through it", true,
                      selectedChain == (int) HostGraph::Chain::master);
    }

    if (targetKind < 0 || targetKind == (int) stemdeck::SattariFxRack::TargetKind::channel)
    {
        if (targetKind < 0) menu.addSeparator();
        menu.addSectionHeader ("Channels");
        menu.addItem (micId, "Microphone", true,
                      selectedChain == (int) HostGraph::Chain::mic);
        for (int i = 0; i < processorRef.getNumChannels(); ++i)
        {
            const int slot = processorRef.getChannelSlot (i);
            if (! juce::isPositiveAndBelow (slot, HostGraph::kNumChannelChains)) continue;
            const int chain = (int) HostGraph::channelChain (slot);
            const auto letter = juce::String::charToString ((juce_wchar) ('A' + slot));
            auto name = processorRef.getChannelDisplayName (i).trim();
            if (name.isEmpty()) name = "Channel " + letter;
            menu.addItem (channelBase + chain, "Channel " + letter + ", " + name,
                          true, selectedChain == chain);
        }
    }

    if (targetKind < 0 || targetKind == (int) stemdeck::SattariFxRack::TargetKind::stem)
    {
        if (targetKind < 0) menu.addSeparator();
        menu.addSectionHeader ("One stem");
        static const char* const stemNames[4] = { "Drums", "Bass", "Other", "Vocals" };
        for (int i = 0; i < processorRef.getNumChannels(); ++i)
        {
            const int slot = processorRef.getChannelSlot (i);
            if (processorRef.getChannelType (i) != ChannelType::trackDeck
                || ! juce::isPositiveAndBelow (slot, HostGraph::kNumDecks)) continue;
            juce::PopupMenu stems;
            for (int stem = 0; stem < HostGraph::kNumStemsPerDeck; ++stem)
            {
                const int chain = (int) HostGraph::stemChain (slot, stem);
                stems.addItem (stemBase + chain, stemNames[stem], true, selectedChain == chain);
            }
            const auto letter = juce::String::charToString ((juce_wchar) ('A' + slot));
            auto name = processorRef.getChannelDisplayName (i).trim();
            if (name.isEmpty()) name = "Track";
            menu.addSubMenu ("Channel " + letter + ", " + name, stems);
        }
    }

    auto targetArea = fxRack.targetPickerBounds();
    if (targetArea.isEmpty()) targetArea = fxRack.getLocalBounds().removeFromTop (28);
    stemdeck::inBlocksLook (menu).showMenuAsync (
        juce::PopupMenu::Options().withTargetComponent (&fxRack)
            .withTargetScreenArea (fxRack.localAreaToGlobal (targetArea)),
        [safe = juce::Component::SafePointer<MainPluginEditor> (this)] (int result)
        {
            if (safe == nullptr || result == 0) return;
            int chain = -1;
            if (result == masterId) chain = (int) HostGraph::Chain::master;
            else if (result == micId) chain = (int) HostGraph::Chain::mic;
            else if (result >= stemBase) chain = result - stemBase;
            else if (result >= channelBase) chain = result - channelBase;
            if (chain >= 0 && safe->fxRack.selectChain (chain))
            {
                safe->pluginChainSelector.setSelectedId (chain + 1, juce::dontSendNotification);
                safe->fxRack.setStatus ({});
                safe->recordStatus.setText ("FX route -> " + safe->fxRack.currentTargetName(),
                                            juce::dontSendNotification);
            }
        });
}

void MainPluginEditor::setDeckToolTab (int deckIndex, int tab)
{
    auto& dc = deckControls[(size_t) deckIndex];
    const bool changed = dc.activeToolTab != tab;
    dc.activeToolTab = tab;
    for (int channel = 0; channel < processorRef.getNumChannels(); ++channel)
        if (processorRef.getChannelType (channel) == ChannelType::trackDeck
            && processorRef.getChannelSlot (channel) == deckIndex)
        {
            processorRef.setChannelEditorPage (channel, tab);
            break;
        }
    for (int t = 0; t < DeckControls::NumToolTabs; ++t)
        dc.toolTabs[(size_t) t].setToggleState (t == tab, juce::dontSendNotification);
    applyDeckToolTabVisibility (deckIndex);
    resized();   // populates deckTabPanelBounds for the fade below

    if (! changed)
        return;

    // Reference §3: the swap is a 160ms crossfade, interruptible — "that transition is
    // where the Apple-clean feel lives". Rather than enumerate every control per tab a
    // second time (the enumeration in applyDeckToolTabVisibility is already long and
    // would drift), fade whatever now occupies the tab's well. New controls added to a
    // tab inherit the transition for free.
    const auto well = deckTabPanelBounds[(size_t) deckIndex];
    if (well.isEmpty())
        return;

    auto& anim = juce::Desktop::getInstance().getAnimator();
    for (auto* c : getChildren())
    {
        if (c == nullptr || ! c->isVisible()) continue;
        const auto b = c->getBounds();
        if (b.isEmpty() || ! well.contains (b.getCentre())) continue;

        anim.cancelAnimation (c, false);   // interruptible: pick up from where it is
        c->setAlpha (0.0f);
        anim.fadeIn (c, stemdeck::tokens::durState);
    }
}

void MainPluginEditor::applyDeckToolTabVisibility (int deckIndex)
{
    auto& dc = deckControls[(size_t) deckIndex];
    const int tab = dc.activeToolTab;

    const bool cue  = tab == DeckControls::TabCue;
    const bool loop = tab == DeckControls::TabLoop;
    const bool fx   = tab == DeckControls::TabFx;
    const bool sync = tab == DeckControls::TabSync;
    const bool src  = tab == DeckControls::TabSrc;

    for (auto& b : dc.hotCues)        b.setVisible (cue);
    dc.introEndBtn.setVisible (cue);
    dc.outroStartBtn.setVisible (cue);
    dc.loopIn.setVisible (loop); dc.loopOut.setVisible (loop); dc.loopToggle.setVisible (loop);
    dc.loopHalf.setVisible (loop); dc.loopDouble.setVisible (loop);
    dc.slipButton.setVisible (loop);
    dc.quantizeButton.setVisible (loop);
    for (auto& b : dc.beatRollBtns)  b.setVisible (loop);
    for (auto& b : dc.beatJumpBack)  b.setVisible (loop);
    for (auto& b : dc.beatJumpFwd)   b.setVisible (loop);
    dc.reverbMix.setVisible (true);   // lives in the stem strip's FX cell now
    dc.echoMix.setVisible (fx); dc.macroKnob.setVisible (fx);
    for (auto& k : dc.stemFilt)  k.setVisible (fx);
    for (auto& k : dc.stemSend)  k.setVisible (fx);
    for (auto& k : dc.stemPitch) k.setVisible (fx);
    dc.stemGains[(size_t) DeckPlayer::fullMixStem].setVisible (src);   // FULL trim in SRC tab
    dc.extractMidi.setVisible (src);
    dc.extractDrums.setVisible (src);
    dc.bpm.setVisible (sync); dc.beatOffset.setVisible (sync); dc.downbeat.setVisible (sync);
    dc.tempoInterpretation.setVisible (sync); dc.syncMode.setVisible (sync); dc.keyTarget.setVisible (sync);
    dc.load.setVisible (src); dc.aiStems.setVisible (src); dc.loadStem.setVisible (src); dc.stemLane.setVisible (src);
    dc.liveKey.setVisible (sync); dc.keyLock.setVisible (sync);   // key controls live in the SYNC tab
}

// ── Hot cue helpers ───────────────────────────────────────────────────────────

double MainPluginEditor::quantizedDeckPosition (int deckIndex, double seconds) const
{
    if (! juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks))
        return juce::jmax (0.0, seconds);

    // OFF / 1 bar / 1/2 beat / 1/4 beat / 1/8 beat. Bar quantization is anchored
    // to the detected downbeat; subdivisions interpolate the actual variable-tempo
    // grid instead of assuming the whole track has one fixed period.
    static constexpr std::array<double, 5> quantumBeats { 0.0, 4.0, 0.5, 0.25, 0.125 };
    const int quantIndex = juce::jlimit (0, 4, stripQuant[(size_t) deckIndex]);
    const double quantum = quantumBeats[(size_t) quantIndex];
    if (quantum <= 0.0)
        return juce::jmax (0.0, seconds);

    const auto analysis = processorRef.getDeckActiveAnalysis (deckIndex);
    const double sampleRate = analysis.sampleRate;
    const auto& grid = analysis.beatGridSamples;
    double resultSeconds = seconds;

    if (sampleRate > 0.0 && grid.size() >= 2)
    {
        const double sourceSample = seconds * sampleRate;
        const auto locateBeat = [&grid] (double sample)
        {
            if (sample <= grid.front())
                return (sample - grid.front()) / juce::jmax (1.0, grid[1] - grid[0]);
            if (sample >= grid.back())
                return (double) (grid.size() - 1)
                     + (sample - grid.back())
                       / juce::jmax (1.0, grid.back() - grid[grid.size() - 2]);
            const auto hi = std::lower_bound (grid.begin(), grid.end(), sample);
            const auto upper = (size_t) std::distance (grid.begin(), hi);
            const size_t lower = upper - 1;
            return (double) lower
                 + (sample - grid[lower]) / juce::jmax (1.0, grid[upper] - grid[lower]);
        };
        const auto sampleForBeat = [&grid] (double beat)
        {
            if (beat <= 0.0)
                return grid.front() + beat * (grid[1] - grid[0]);
            const double lastBeat = (double) (grid.size() - 1);
            if (beat >= lastBeat)
                return grid.back() + (beat - lastBeat)
                     * (grid.back() - grid[grid.size() - 2]);
            const size_t lower = (size_t) std::floor (beat);
            const double fraction = beat - (double) lower;
            return grid[lower] + fraction * (grid[lower + 1] - grid[lower]);
        };

        const double downbeatBeat = locateBeat (analysis.downbeatSample);
        const double sourceBeat = locateBeat (sourceSample);
        const double snappedBeat = downbeatBeat
            + std::round ((sourceBeat - downbeatBeat) / quantum) * quantum;
        resultSeconds = sampleForBeat (snappedBeat) / sampleRate;
    }
    else
    {
        const float bpm = processorRef.parameters().getRawParameterValue (
            deckPrefix (deckIndex) + "Bpm")->load();
        const double beatSeconds = 60.0 / juce::jmax (1.0f, bpm);
        const double originSeconds = sampleRate > 0.0
                                   ? analysis.downbeatSample / sampleRate : 0.0;
        const double beat = (seconds - originSeconds) / beatSeconds;
        resultSeconds = originSeconds + std::round (beat / quantum) * quantum * beatSeconds;
    }

    const double total = processorRef.getDeckTotalSeconds (deckIndex);
    return total > 0.0 ? juce::jlimit (0.0, total, resultSeconds)
                       : juce::jmax (0.0, resultSeconds);
}

static const std::array<juce::Colour, 8> kHotCueColours {{
    juce::Colour (0xFFE03030), juce::Colour (0xFF3090E0), juce::Colour (0xFF30C050),
    juce::Colour (0xFFE0B020), juce::Colour (0xFFB040E0), juce::Colour (0xFFE06020),
    juce::Colour (0xFF20C8C8), juce::Colour (0xFFE040A0),
}};

void MainPluginEditor::setupHotCueButtons (int deckIndex)
{
    auto& dc = deckControls[(size_t) deckIndex];
    for (int c = 0; c < MainPluginProcessor::numHotCues; ++c)
    {
        auto& btn = dc.hotCues[(size_t) c];
        btn.setButtonText (juce::String (c + 1));
        btn.setClickingTogglesState (false);
        // Empty by default: calm neutral pad. refreshHotCueButtonColours lights it
        // up in its cue colour only once a cue is actually stored there.
        btn.setColour (juce::TextButton::buttonColourId,   stemdeck::tokens::c (stemdeck::tokens::bgControl));
        btn.setColour (juce::TextButton::textColourOffId,  stemdeck::tokens::c (stemdeck::tokens::fgMuted));
        btn.setColour (juce::TextButton::textColourOnId,   stemdeck::tokens::c (stemdeck::tokens::fgPrimary));
        btn.setTooltip ("Hot cue " + juce::String (c + 1)
                        + " - click to drop a cue at the playhead, or jump to it. "
                          "Alt-click clears; " + stemdeck::platform::commandKeyName + "-click jumps + sets a 1-bar loop.");
        btn.onClick = [this, deckIndex, c]
        {
            handleHotCuePress (deckIndex, c, juce::ModifierKeys::getCurrentModifiers());
        };
        addAndMakeVisible (btn);
    }

    // Intro end / Outro start buttons (CUE tab, second row)
    auto setupDJMarker = [&] (juce::TextButton& btn, juce::Colour col, bool isIntro)
    {
        setupButton (btn);
        btn.setClickingTogglesState (true);
        btn.setColour (juce::TextButton::buttonOnColourId, col.withAlpha (0.65f));
        btn.setTooltip (isIntro
            ? "Set Intro End: marks where the intro finishes (click again to clear)"
            : "Set Outro Start: marks where the outro begins (click again to clear)");
        btn.onClick = [this, &btn, deckIndex, isIntro]
        {
            if (btn.getToggleState())
            {
                const double pos = processorRef.getDeckPlayheadSeconds (deckIndex);
                if (isIntro) processorRef.setIntroEnd   (deckIndex, pos);
                else         processorRef.setOutroStart (deckIndex, pos);
            }
            else
            {
                if (isIntro) processorRef.clearIntroEnd   (deckIndex);
                else         processorRef.clearOutroStart (deckIndex);
            }
        };
        addAndMakeVisible (btn);
    };
    setupDJMarker (dc.introEndBtn,   stemdeck::tokens::c (stemdeck::tokens::markerIntro), true);
    setupDJMarker (dc.outroStartBtn, stemdeck::tokens::c (stemdeck::tokens::markerOutro), false);
}

void MainPluginEditor::handleHotCuePress (int deckIndex, int cueIndex, juce::ModifierKeys mods)
{
    if (mods.isAltDown())
    {
        // Alt+click = clear cue
        processorRef.clearHotCue (deckIndex, cueIndex);
    }
    else if (mods.isShiftDown() || processorRef.getHotCue (deckIndex, cueIndex) < 0.0)
    {
        // Shift+click or unset cue = set at current playhead
        processorRef.setHotCue (deckIndex, cueIndex,
                                quantizedDeckPosition (deckIndex,
                                    processorRef.getDeckPlayheadSeconds (deckIndex)));
    }
    else if (mods.isCtrlDown() || mods.isCommandDown())
    {
        // Ctrl/Cmd+click = Goto+Loop: jump to cue and set a 1-bar loop from there
        const double cuePos = processorRef.getHotCue (deckIndex, cueIndex);
        if (cuePos >= 0.0)
        {
            const float bpm = *processorRef.parameters().getRawParameterValue (deckPrefix (deckIndex) + "Bpm");
            const double barSeconds = (60.0 / juce::jmax (1.0f, bpm)) * 4.0;
            processorRef.jumpToHotCue (deckIndex, cueIndex);
            processorRef.setDeckLoopSeconds (deckIndex, cuePos, cuePos + barSeconds);
            processorRef.setDeckLoopActive (deckIndex, true);
            updateLoopButtonStates (deckIndex);
            updateWaveformLoopRegion (deckIndex);
        }
    }
    else
    {
        // Normal click = jump to cue
        processorRef.jumpToHotCue (deckIndex, cueIndex);
    }
    refreshHotCueButtonColours (deckIndex);
    updateWaveformHotCues (deckIndex);
}

void MainPluginEditor::refreshHotCueButtonColours (int deckIndex)
{
    auto& dc = deckControls[(size_t) deckIndex];
    for (int c = 0; c < MainPluginProcessor::numHotCues; ++c)
    {
        const bool isSet = processorRef.getHotCue (deckIndex, c) >= 0.0;
        // Set cue = its colour + ink number; empty = neutral pad + muted number.
        dc.hotCues[(size_t) c].setColour (juce::TextButton::buttonColourId,
            isSet ? kHotCueColours[(size_t) c].withAlpha (0.55f)
                  : stemdeck::tokens::c (stemdeck::tokens::bgControl));
        dc.hotCues[(size_t) c].setColour (juce::TextButton::textColourOffId,
            isSet ? stemdeck::tokens::c (stemdeck::tokens::fgPrimary) : stemdeck::tokens::c (stemdeck::tokens::fgMuted));
    }
}

void MainPluginEditor::updateWaveformHotCues (int deckIndex)
{
    auto* wave = deckWaves[(size_t) deckIndex].get();
    std::array<WaveformDisplay::HotCue, WaveformDisplay::numHotCues> cues {};
    for (int c = 0; c < WaveformDisplay::numHotCues; ++c)
    {
        cues[(size_t) c].seconds = processorRef.getHotCue (deckIndex, c);
        cues[(size_t) c].colour  = kHotCueColours[(size_t) c];
    }
    if (wave != nullptr)
        wave->setHotCues (cues);

    if (auto* region = deckWaveRegions[(size_t) deckIndex].get())
    {
        std::array<stemdeck::WaveformRegion::HotCue, MainPluginProcessor::numHotCues> regionCues {};
        const double total = processorRef.getDeckTotalSeconds (deckIndex);
        for (int c = 0; c < MainPluginProcessor::numHotCues; ++c)
        {
            const double seconds = processorRef.getHotCue (deckIndex, c);
            regionCues[(size_t) c] = {
                seconds >= 0.0 && total > 0.0 ? (float) (seconds / total) : -1.0f,
                kHotCueColours[(size_t) c], c + 1
            };
        }
        region->setHotCues (regionCues);
    }
}

// ── Loop helpers ─────────────────────────────────────────────────────────────

void MainPluginEditor::setupLoopControls (int deckIndex)
{
    auto& dc = deckControls[(size_t) deckIndex];
    const auto accent = deckAccent (deckIndex);

    setupButton (dc.loopIn);
    dc.loopIn.onClick = [this, deckIndex]
    {
        // Set loop-in at current playhead; if loop-out already set keep it, else set 2-bar ahead
        const double pos = quantizedDeckPosition (
            deckIndex, processorRef.getDeckPlayheadSeconds (deckIndex));
        double loopOut   = processorRef.getDeckLoopOutSeconds (deckIndex);
        if (loopOut < pos)
        {
            const float bpm = *processorRef.parameters().getRawParameterValue (deckPrefix (deckIndex) + "Bpm");
            loopOut = pos + (60.0 / juce::jmax (1.0f, bpm)) * 8.0;  // 2 bars default
        }
        processorRef.setDeckLoopSeconds (deckIndex, pos, loopOut);
        processorRef.setDeckLoopActive (deckIndex, true);
        updateLoopButtonStates (deckIndex);
        updateWaveformLoopRegion (deckIndex);
    };
    addAndMakeVisible (dc.loopIn);

    setupButton (dc.loopOut);
    dc.loopOut.onClick = [this, deckIndex]
    {
        const double pos    = quantizedDeckPosition (
            deckIndex, processorRef.getDeckPlayheadSeconds (deckIndex));
        const double loopIn = juce::jmax (0.0, processorRef.getDeckLoopInSeconds (deckIndex));
        processorRef.setDeckLoopSeconds (deckIndex, loopIn, pos);
        processorRef.setDeckLoopActive (deckIndex, true);
        updateLoopButtonStates (deckIndex);
        updateWaveformLoopRegion (deckIndex);
    };
    addAndMakeVisible (dc.loopOut);

    setupButton (dc.loopToggle);
    dc.loopToggle.setClickingTogglesState (false);
    dc.loopToggle.setColour (juce::TextButton::buttonOnColourId, accent.withAlpha (0.6f));
    dc.loopToggle.onClick = [this, deckIndex]
    {
        processorRef.setDeckLoopActive (deckIndex, ! processorRef.isDeckLoopActive (deckIndex));
        updateLoopButtonStates (deckIndex);
        updateWaveformLoopRegion (deckIndex);
    };
    addAndMakeVisible (dc.loopToggle);

    setupButton (dc.loopHalf);
    dc.loopHalf.onClick = [this, deckIndex]
    {
        const double in  = processorRef.getDeckLoopInSeconds (deckIndex);
        const double out = processorRef.getDeckLoopOutSeconds (deckIndex);
        if (in >= 0.0 && out > in)
        {
            const double mid = in + (out - in) * 0.5;
            processorRef.setDeckLoopSeconds (deckIndex, in, mid);
            updateWaveformLoopRegion (deckIndex);
        }
    };
    addAndMakeVisible (dc.loopHalf);

    setupButton (dc.loopDouble);
    dc.loopDouble.onClick = [this, deckIndex]
    {
        const double in  = processorRef.getDeckLoopInSeconds (deckIndex);
        const double out = processorRef.getDeckLoopOutSeconds (deckIndex);
        if (in >= 0.0 && out > in)
        {
            processorRef.setDeckLoopSeconds (deckIndex, in, out + (out - in));
            updateWaveformLoopRegion (deckIndex);
        }
    };
    addAndMakeVisible (dc.loopDouble);
}

void MainPluginEditor::updateLoopButtonStates (int deckIndex)
{
    const bool active = processorRef.isDeckLoopActive (deckIndex);
    deckControls[(size_t) deckIndex].loopToggle.setToggleState (active, juce::dontSendNotification);
}

// ── Slip mode + loop roll ─────────────────────────────────────────────────────

void MainPluginEditor::setupSlipAndRoll (int deckIndex)
{
    auto& dc = deckControls[(size_t) deckIndex];
    const auto accent = deckAccent (deckIndex);

    // Slip button: toggles slip mode on/off
    setupButton (dc.slipButton);
    dc.slipButton.setClickingTogglesState (true);
    dc.slipButton.setColour (juce::TextButton::buttonOnColourId, stemdeck::tokens::c (stemdeck::tokens::markerIntro).withAlpha (0.5f));
    dc.slipButton.setTooltip ("Slip mode: a shadow playhead advances at 1x while you loop/scratch. Disable to snap back.");
    dc.slipButton.onClick = [this, deckIndex]
    {
        processorRef.setDeckSlipEnabled (deckIndex, deckControls[(size_t) deckIndex].slipButton.getToggleState());
    };
    addAndMakeVisible (dc.slipButton);

    setupButton (dc.quantizeButton);
    dc.quantizeButton.setTooltip (
        "Quantize cue and loop markers to the detected grid: Off, 1 bar, 1/2, 1/4, or 1/8 beat");
    dc.quantizeButton.onClick = [this, deckIndex]
    {
        static constexpr std::array<const char*, 5> labels {
            "Q OFF", "Q BAR", "Q 1/2", "Q 1/4", "Q 1/8" };
        auto& value = stripQuant[(size_t) deckIndex];
        value = (value + 1) % (int) labels.size();
        deckControls[(size_t) deckIndex].quantizeButton.setButtonText (
            labels[(size_t) value]);
    };
    addAndMakeVisible (dc.quantizeButton);

    // Beat roll buttons: press = loop+slip for that BEAT length; release = snap
    // back. The previous implementation multiplied these beat labels by a four-
    // beat BAR and armed a permanent loop from onClick (mouse-up), so "1/4" made
    // a full-beat loop and never reliably released.
    static constexpr std::array<const char*, 6> kLabels { "1/4","1/2","1","2","4","8" };
    static constexpr std::array<double, 6>      kLen    { 0.25, 0.5, 1.0, 2.0, 4.0, 8.0 };
    for (int b = 0; b < 6; ++b)
    {
        auto& btn = dc.beatRollBtns[(size_t) b];
        btn.setButtonText (kLabels[(size_t) b]);
        setupButton (btn);
        btn.setColour (juce::TextButton::buttonOnColourId, accent.withAlpha (0.55f));
        btn.setTooltip ("Hold for a " + juce::String (kLabels[(size_t) b])
                        + "-beat slip roll; release to return to the shadow playhead");
        btn.onStateChange = [this, deckIndex, b]
        {
            auto& controls = deckControls[(size_t) deckIndex];
            auto& rollButton = controls.beatRollBtns[(size_t) b];
            if (! rollButton.isDown())
            {
                if (controls.loopRollActive)
                {
                    processorRef.endDeckLoopRoll (deckIndex);
                    controls.loopRollActive = false;
                }
                return;
            }

            if (controls.loopRollActive)
                processorRef.endDeckLoopRoll (deckIndex);
            const float bpm = *processorRef.parameters().getRawParameterValue (deckPrefix (deckIndex) + "Bpm");
            const double rollLen = kLen[(size_t) b] * 60.0 / juce::jmax (1.0f, bpm);
            processorRef.beginDeckLoopRoll (deckIndex, rollLen);
            controls.loopRollActive = true;
        };
        addAndMakeVisible (btn);
    }
}

void MainPluginEditor::updateSlipButtonState (int deckIndex)
{
    const bool slip = processorRef.isDeckSlipEnabled (deckIndex);
    deckControls[(size_t) deckIndex].slipButton.setToggleState (slip, juce::dontSendNotification);
}

// ── Superknob / FX macro ──────────────────────────────────────────────────────

void MainPluginEditor::setupMacroKnob (int deckIndex)
{
    auto& dc = deckControls[(size_t) deckIndex];
    setupSlider (dc.macroKnob, true);
    dc.macroKnob.setRange (0.0, 1.0);
    dc.macroKnob.setValue (0.0, juce::dontSendNotification);
    dc.macroKnob.setTooltip ("Adaptive FX Macro: profile selected in Flow; captured as editable automation");
    dc.macroKnob.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    dc.macroKnob.setPopupDisplayEnabled (true, true, this);
    dc.macroKnob.onValueChange = [this, deckIndex]
    {
        const float v = (float) deckControls[(size_t) deckIndex].macroKnob.getValue();
        const auto profile = (stemdeck::performance::MacroProfile)
            processorRef.getMacroProfileChoice();
        const auto frame = stemdeck::performance::AdaptiveFxMacro::frame (profile, v);
        auto setPlain = [this] (const juce::String& id, float plain)
        {
            if (auto* p = processorRef.parameters().getParameter (id))
                p->setValueNotifyingHost (p->convertTo0to1 (plain));
        };
        const auto prefix = deckPrefix (deckIndex);
        setPlain (prefix + "RevMix", frame.reverb);
        setPlain (prefix + "EchoMix", frame.echo);
        setPlain (prefix + "Filter", frame.filter);
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
            setPlain (prefix + "Stem" + DeckPlayer::stemLaneId (lane) + "Send", frame.stemSend);
    };
    addAndMakeVisible (dc.macroKnob);
}

// ── Follow actions ────────────────────────────────────────────────────────────

void MainPluginEditor::showFollowActionMenu (int laneIndex, int clipIndex)
{
    const auto& allClips = arrangementView.getClips();
    if (! juce::isPositiveAndBelow (laneIndex, (int) allClips.size())) return;
    const auto& lane = allClips[(size_t) laneIndex];
    if (! juce::isPositiveAndBelow (clipIndex, (int) lane.size())) return;

    juce::PopupMenu m;
    m.addSectionHeader ("Follow Action");
    m.addItem (1, "None",        true, lane[(size_t) clipIndex].followAction == ArrangementRecorderView::FollowAction::None);
    m.addItem (2, "Next clip",   true, lane[(size_t) clipIndex].followAction == ArrangementRecorderView::FollowAction::Next);
    m.addItem (3, "Prev clip",   true, lane[(size_t) clipIndex].followAction == ArrangementRecorderView::FollowAction::Prev);
    m.addItem (4, "Random other",true, lane[(size_t) clipIndex].followAction == ArrangementRecorderView::FollowAction::RandomOther);
    m.addItem (5, "Stop",        true, lane[(size_t) clipIndex].followAction == ArrangementRecorderView::FollowAction::Stop);

    stemdeck::inBlocksLook (m).showMenuAsync (
        juce::PopupMenu::Options().withTargetComponent (this),
        [safe = juce::Component::SafePointer<MainPluginEditor> (this),
         laneIndex, clipIndex] (int r)
    {
        if (safe == nullptr || r < 1) return;
        const auto& allClips2 = safe->arrangementView.getClips();
        if (! juce::isPositiveAndBelow (laneIndex, (int) allClips2.size())) return;
        auto snap = safe->arrangementView.captureLaneState (laneIndex);
        auto& lane2 = const_cast<std::vector<ArrangementRecorderView::LaneClip>&> (
            safe->arrangementView.getClips()[(size_t) laneIndex]);
        if (juce::isPositiveAndBelow (clipIndex, (int) lane2.size()))
        {
            switch (r)
            {
                case 1: lane2[(size_t) clipIndex].followAction = ArrangementRecorderView::FollowAction::None; break;
                case 2: lane2[(size_t) clipIndex].followAction = ArrangementRecorderView::FollowAction::Next; break;
                case 3: lane2[(size_t) clipIndex].followAction = ArrangementRecorderView::FollowAction::Prev; break;
                case 4: lane2[(size_t) clipIndex].followAction = ArrangementRecorderView::FollowAction::RandomOther; break;
                case 5: lane2[(size_t) clipIndex].followAction = ArrangementRecorderView::FollowAction::Stop; break;
                default: break;
            }
            safe->arrangementView.commitEdit (snap, "What plays next");
        }
    });
}

void MainPluginEditor::applyFollowAction (int laneIndex, int clipIndex)
{
    using FA = ArrangementRecorderView::FollowAction;
    const auto& allClips = arrangementView.getClips();

    // Always clear running state; follow action may re-queue
    arrangementView.setSlotState (laneIndex, ArrangementRecorderView::SlotState::Idle);

    if (! juce::isPositiveAndBelow (laneIndex, (int) allClips.size())) return;
    const auto& lane = allClips[(size_t) laneIndex];
    if (! juce::isPositiveAndBelow (clipIndex, (int) lane.size())) return;

    const auto fa   = lane[(size_t) clipIndex].followAction;
    const float prob = lane[(size_t) clipIndex].followProbability;
    const int numClips = (int) lane.size();

    if (fa == FA::None || fa == FA::Stop) return;

    // Probability gate
    if (juce::Random::getSystemRandom().nextFloat() > prob) return;

    switch (fa)
    {
        case FA::None:
        case FA::Stop:
            break;
        case FA::Next:
            arrangementView.triggerSlot (laneIndex, (clipIndex + 1) % numClips);
            break;
        case FA::Prev:
            arrangementView.triggerSlot (laneIndex, (clipIndex - 1 + numClips) % numClips);
            break;
        case FA::RandomOther:
            if (numClips > 1)
            {
                int next;
                do { next = juce::Random::getSystemRandom().nextInt (numClips); } while (next == clipIndex);
                arrangementView.triggerSlot (laneIndex, next);
            }
            break;
    }
}

void MainPluginEditor::updateWaveformLoopRegion (int deckIndex)
{
    auto* wave = deckWaves[(size_t) deckIndex].get();
    auto* region = deckWaveRegions[(size_t) deckIndex].get();
    const double in  = processorRef.getDeckLoopInSeconds (deckIndex);
    const double out = processorRef.getDeckLoopOutSeconds (deckIndex);
    const double total = processorRef.getDeckTotalSeconds (deckIndex);
    const bool active = processorRef.isDeckLoopActive (deckIndex);
    if (in >= 0.0 && out > in)
    {
        if (wave != nullptr) wave->setLoopRegion (in, out, active);
        if (region != nullptr && total > 0.0)
            region->setLoopRegion ((float) (in / total), (float) (out / total), active);
    }
    else
    {
        if (wave != nullptr) wave->clearLoopRegion();
        if (region != nullptr) region->clearLoopRegion();
    }
}

// ── Camelot wheel popup ───────────────────────────────────────────────────────

void MainPluginEditor::showCamelotWheel (int deckIndex)
{
    // Interactive Camelot wheel (§6.1): the geometry IS the control. The focused
    // deck's key is highlighted, other decks are marked, and clicking a wedge
    // transposes the focused deck there (Auto Pitch, via its KeyTarget).
    const int focus = juce::isPositiveAndBelow (deckIndex, MainPluginProcessor::numDecks)
                    ? deckIndex : focusedDeck;

    auto slotFor = [] (const TrackAnalysis& a, stemdeck::CamelotSlot& out) -> bool
    {
        if (! a.hasKey()) return false;
        out.number = stemdeck::camelotNumberFor (a.keyPitchClass, a.keyIsMinor);
        out.minor  = a.keyIsMinor;
        return true;
    };

    auto wheel = std::make_unique<stemdeck::CamelotWheelComponent>();
    wheel->setSize (320, 360);

    const auto anaF = processorRef.getDeckActiveAnalysis (focus);
    stemdeck::CamelotSlot cur;
    const bool haveCur = slotFor (anaF, cur);
    wheel->setCurrent (cur, haveCur);

    std::vector<stemdeck::CamelotDeckMark> marks;
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
        if (d != focus)
        {
            stemdeck::CamelotSlot s;
            if (slotFor (processorRef.getDeckActiveAnalysis (d), s))
                marks.push_back ({ s, deckAccent (d), d, true });
        }
    wheel->setOthers (marks);

    // Suggestion with reasoning (§6.1): pick the compatible move that costs the
    // fewest semitones to line up with another loaded deck.
    if (haveCur)
    {
        const int curPc = stemdeck::pitchClassForCamelot (cur.number, cur.minor);
        int bestCost = 99; juce::String best;
        for (const auto& m : marks)
        {
            const int mpc = stemdeck::pitchClassForCamelot (m.slot.number, m.slot.minor);
            const int cost = std::abs (stemdeck::semitoneDistance (curPc, mpc));
            if (cost > 0 && cost < bestCost)
            {
                bestCost = cost;
                best = "Channel " + juce::String::charToString ((juce::juce_wchar) ('A' + m.deckIndex))
                     + " is " + stemdeck::camelotLabel (m.slot) + " - transpose "
                     + juce::String (cost) + " semitone" + (cost == 1 ? "" : "s") + " to match.";
            }
        }
        wheel->setSuggestion (best.isNotEmpty() ? best
                              : "Adjacent wedges are harmonically compatible; across the wheel clashes.");
    }
    else
    {
        wheel->setSuggestion ("No key found for this channel yet.");
    }

    const int curPcForPick = haveCur ? stemdeck::pitchClassForCamelot (cur.number, cur.minor) : -1;
    wheel->onPick = [safe = juce::Component::SafePointer<MainPluginEditor> (this), focus, curPcForPick]
                    (stemdeck::CamelotSlot picked, bool perStem)
    {
        if (safe == nullptr) return;
        const int pc = stemdeck::pitchClassForCamelot (picked.number, picked.minor);
        const juce::String deckL = juce::String::charToString ((juce::juce_wchar) ('A' + focus));

        if (perStem)
        {
            // Per-stem key lock (§7 tier-2): pitch the TONAL stems (bass/music/vocals)
            // by the semitone delta; leave DRUMS unpitched (pitched drums sound wrong).
            // This is the "polytuning" tier — only possible because we have separation.
            if (curPcForPick < 0) return;
            const int delta = TrackAnalyzer::nearestSemitoneDelta (curPcForPick, pc);
            safe->applyPerStemKeyLock (focus, delta);
            safe->recordStatus.setText ("Channel " + deckL + " per-stem key lock -> "
                                        + stemdeck::camelotLabel (picked) + "  (" + (delta >= 0 ? "+" : "")
                                        + juce::String (delta) + " st, drums untouched)", juce::dontSendNotification);
        }
        else
        {
            // Whole track: the channel's own key-locked pitch moves it onto the wedge picked.
            // Major and minor both count: a wedge's two keys are relatives, so a C major song
            // picked onto 8A stays where it is (8B, the same notes), and A minor onto 8B too.
            // (This used to set KeyTarget, which moved the tonic only: C major onto 8A went
            // down 3 semitones to A major, a different wedge.)
            namespace km = stemdeck::keymatch;
            auto& proc = safe->processorRef;
            const auto track = proc.getDeckTrackKey (focus);
            if (! track.valid()) return;
            const auto set = [&proc] (const juce::String& id, float v)
            { if (auto* p = proc.parameters().getParameter (id)) p->setValueNotifyingHost (p->convertTo0to1 (v)); };
            const km::Key target { pc, picked.minor };
            safe->pushKeysStep ("Key of channel " + deckL + " to " + stemdeck::camelotLabel (picked), focus);
            set (deckPrefix (focus) + "KeyTarget", 0.0f);                  // the old tonic-only target off
            const int base = proc.getDeckKeyMatchShift (focus);
            const int shift = km::shiftFor (km::transposed (track, base), target, km::Mode::sameKey);
            set (deckPrefix (focus) + "KeyLock", 1.0f);
            set (deckPrefix (focus) + "Pitch", (float) shift);
            const auto landed = km::transposed (track, base + shift);
            safe->recordStatus.setText ("Channel " + deckL + " now in " + km::keyName (landed) + " " + km::camelotLabel (landed)
                                            + " (" + (shift >= 0 ? "+" : "") + juce::String (shift) + " st)",
                                        juce::dontSendNotification);
            safe->refreshChannelBoard();
        }
    };

    const auto onBoard = boardReadoutBounds (focus, true);
    auto anchor = ! onBoard.isEmpty() ? onBoard : ! deckKeyChipBounds[(size_t) focus].isEmpty() ? deckKeyChipBounds[(size_t) focus]
                                                                : camelotButton.getBounds();
    juce::CallOutBox::launchAsynchronously (std::move (wheel), anchor, this);
}

// ── Library meta info ─────────────────────────────────────────────────────────

void MainPluginEditor::showLibraryMeta (const juce::File& file)
{
    if (! file.existsAsFile()) { libraryMetaLabel.setText ({}, juce::dontSendNotification); return; }
    // Show what we know without full analysis (duration via thumbnail if loaded)
    libraryMetaLabel.setText (file.getFileName() + u8 ("  \xe2\x80\xa2  ") + file.getFileExtension().toUpperCase(),
                               juce::dontSendNotification);
}

// ── MIDI learn — real controller mapping ───────────────────────────────────────
