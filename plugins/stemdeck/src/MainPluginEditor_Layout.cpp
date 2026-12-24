// MainPluginEditor — resized() and the per-surface layout passes.
// Split out of MainPluginEditor.cpp (2026-12-05) so no single editor file
// carries every surface. Members are declared in MainPluginEditor.h.
#include "MainPluginEditor.h"
#include "ChannelNaming.h"
#include "MainPluginEditorInternal.h"
#include "LayoutStack.h"
#include "StructureAnalysis.h"
#include "KeyChroma.h"
#include "ShortcutCapturePanel.h"
#if JucePlugin_Build_Standalone
 #include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

using namespace sdedit;

void MainPluginEditor::resized()
{
    // This state can also change through the command menu and title shortcut, so
    // keep the disclosure label correct even when the button itself was not used.
    advancedToggle.setButtonText (advancedVisible ? "Close Tools" : "Tools");
    advancedToggle.setTooltip (advancedVisible ? "Back to where you were" : "Project files, timing, microphone, MIDI and plug-ins");

    auto area = getLocalBounds().reduced (12);
    auto header = area.removeFromTop (64);
    headerBarBounds = header;
    header = header.reduced (12, 0);

    // ── Header: ONE priority stack, left to right ────────────────────────────
    // This used to be three independent passes — removeFromLeft for the nav and
    // transport, removeFromRight for the tools cluster, and "whatever's left" for
    // the title. Their fixed widths sum to 1528px, so on a 1280-wide window (a
    // 1232px bar) the two passes overran each other by ~296px and removeFromRight
    // silently clamped: the presets combo painted straight over the tempo chip.
    //
    // Expressing the bar as a single stack makes that impossible — LayoutStack
    // sheds whole items, lowest priority first, and never returns overlapping
    // rectangles. Priorities read as "what does a DJ lose last": the transport
    // and the deck nav outrank the tempo readout, which outranks the preset
    // plumbing, which outranks the wordmark.
    {
        namespace L = stemdeck::layout;
        namespace T = stemdeck::tokens;

        enum HdrIdx { hWordmark, hNav0, hNav1, hNav2, hNav3, hSearch, hPlay, hMixer, hFocus, hInspect,
                      hTitle, hTempo, hPresets, hSavePreset, hAddCh, hRemoveCh,
                      hTools, hSettings, hNumItems };

        const bool keeps = processorRef.isRollingCaptureEnabled();
        // compact: a small window has no room for Keep with its words, so it is its icon,
        // and Play All and Record give up some of their padding for it.
        const auto headerItems = [keeps] (bool compact) { return std::vector<L::Item> {
            L::Item::fixed (122, /*pri*/ 2, T::gap9),  // wordmark: first to go when tight
            // Surfaces, in workflow order. Never shed: they are the way out.
            L::Item::fixed (78, /*pri*/ 12, T::gap3),
            L::Item::fixed (78, /*pri*/ 12, T::gap3),
            L::Item::fixed (78, /*pri*/ 12, T::gap3),
            L::Item::fixed (72, /*pri*/ 12, T::gap9),
            // Search is the keyboard way to every action, so it shows on every surface
            // (it used to appear only while Tools was open, and Command-K anchored
            // its panel to the middle of an empty board). Sheds first when tight.
            L::Item::fixed (94, /*pri*/ 3, T::gap5),
            L::Item::flexible (compact ? T::toolButtonTight : 108, 108, 0.0f, /*pri*/ 10, T::gap5), // PLAY ALL
            L::Item::fixed (0, /*pri*/ 0, 0),          // contextual mixer, not header chrome
            L::Item::fixed (0, /*pri*/ 0, 0),          // focus is the source-card model
            L::Item::fixed (0, /*pri*/ 0, 0),          // inspector is contextual below
            // The wordmark is branding: min 0, soaks up leftover, sheds silently.
            L::Item::flexible (0, 0, 1.0f, /*pri*/ 1, T::gap6),
            // One musical-state capsule: project BPM and key (+ its maj/min mode,
            // which key matching needs), always reachable.
            L::Item::fixed (T::tempoReadoutWidth + 2 * T::hitMin + T::keyBoxWidth + T::hitMin
                           + T::gap1 + T::gap4 + T::gap1 + T::gap6 + 2 * T::gap3, /*pri*/ 10, T::gap6),
            // Keep the last two minutes: beside Record, and gone before Tools when tight
            // (it is also in Search and in Arrange).
            L::Item::fixed (! keeps ? 0 : compact ? T::toolIconWidth : 112, /*pri*/ 5, keeps ? T::gap5 : 0),
            // Record is a primary stage action, not a tiny health-bar accessory.
            L::Item::flexible (compact ? T::toolButtonTight : 112, 112, 0.0f, /*pri*/ 10, T::gap5),
            // The channel row already ends in an always-visible + tile. Keeping a
            // second add/remove pair in the header created two competing paths.
            L::Item::fixed (0, /*pri*/ 0, 0),
            L::Item::fixed (0, /*pri*/ 0, 0),
            L::Item::fixed (80,  /*pri*/ 6, T::gap5),  // TOOLS
            L::Item::fixed (42,  /*pri*/ 6, 0),        // gear: a full hit target, not a glyph
        }; };
        auto items = headerItems (false);
        if (keeps && L::columns (header, items)[hPresets].isEmpty()) items = headerItems (true);
        static_assert (hNumItems == 18, "header item count must match the priority table");
        jassert ((int) items.size() == hNumItems);

        const auto cells = L::columns (header, items);

        // Nav cells keep a generous click target and feed navRects, which
        // paint() uses for the segmented icon/label treatment.
        juce::Component* navBtns[4] = { &toggleLibraryButton, &navDecksButton,
                                        &pianoRollButton, &sessionButton };
        for (int i = 0; i < 4; ++i)
        {
            // Tab order follows the workflow: Perform, Session, Arrange, Library.
            // Persisted view IDs (array order) stay unchanged.
            const int railRow = i == 1 ? 0 : i == 3 ? 1 : i == 2 ? 2 : 3;
            const auto cell = cells[(size_t) (hNav0 + railRow)];
            const auto sized = cell.isEmpty() ? cell : cell.withSizeKeepingCentre (cell.getWidth(), 44);
            navRects[(size_t) i] = sized;
            navBtns[i]->setBounds (sized);
            navBtns[i]->setVisible (! sized.isEmpty());
        }
        toggleBrowserButton.setVisible (false);
        toggleBrowserButton.setBounds ({});

        // Height is per-item (34 for transport, 30 for chrome, 28 for the combo);
        // an empty cell means the item was shed, so it gets empty bounds.
        auto place = [&cells] (juce::Component& c, int idx, int h)
        {
            const auto cell = cells[(size_t) idx];
            if (cell.isEmpty()) { c.setVisible (false); c.setBounds ({}); return; }
            c.setVisible (true);
            c.setBounds (cell.withSizeKeepingCentre (cell.getWidth(), h));
        };

        place (title,               hWordmark,   40);
        place (commandButton,       hSearch,     42);
        place (masterPlayButton,    hPlay,       42);
        place (mixerButton,         hMixer,      34);
        place (focusModeButton,     hFocus,      34);
        place (inspectorButton,     hInspect,    34);
        place (topKeepButton,       hPresets,    42);
        place (topRecordButton,     hSavePreset, 42);
        automixButton.setVisible (false); automixButton.setBounds ({});
        safeModeButton.setVisible (false); safeModeButton.setBounds ({});
        automixStatusLabel.setVisible (false); automixStatusLabel.setBounds ({});
        savePresetButton.setVisible (false); savePresetButton.setBounds ({});
        userPresets.setVisible (false); userPresets.setBounds ({});
        place (addChannelButton,    hAddCh,      30);
        place (removeChannelButton, hRemoveCh,   30);
        place (advancedToggle,      hTools,      42);
        place (settingsButton,      hSettings,   42);

        tempoChipBounds = cells[(size_t) hTempo].reduced (0, 8);
        tempoLabel.setVisible (false);
        tempoLabel.setBounds ({});

        // A Label WRAPS when its text does not fit, so a narrow title cell rendered
        // "StemDec / k PRO" across two lines rather than degrading. The wordmark is
        // the lowest-priority thing in the bar: below its legible width it goes.
        // The flexible hTitle cell is now intentional transport breathing room.
        subtitle.setBounds ({});   // mode line retired from the header (mockup layout)
    }

    // ── Project control toolbar ──────────────────────────────────────────────
    // One always-visible place owns project tempo/key/clock and the relationship
    // between the project grid and each track. These controls used to be split
    // between a read-only header chip, Tools and the master-output dock.
    projectToolbarBounds = {};
    {
        namespace L = stemdeck::layout;
        namespace T = stemdeck::tokens;
        enum ProjectIdx { pLabel, pBpm, pTap, pKey, pKeyLock, pClock,
                          pGrid, pMaster, pSyncAll, pAuto, pSafe, pClick,
                          pStatus, pNumItems };
        const std::vector<L::Item> items {
            L::Item::fixed (76,  9, T::gap5),
            L::Item::fixed (140, 10, T::gap4),
            L::Item::fixed (48,  6, T::gap5),
            L::Item::fixed (94,  9, T::gap5),
            // Key lock, clock source, grid mode and master-deck assignment are
            // setup decisions, not gestures performed every few seconds. They
            // remain one click away under Tools, but leave the default bar quiet.
            L::Item::fixed (advancedVisible ? 84 : 0,  5,
                            advancedVisible ? T::gap4 : 0),
            L::Item::fixed (advancedVisible ? 76 : 0,  7,
                            advancedVisible ? T::gap4 : 0),
            L::Item::fixed (advancedVisible ? 92 : 0, 10,
                            advancedVisible ? T::gap5 : 0),
            L::Item::fixed (advancedVisible ? 92 : 0,  8,
                            advancedVisible ? T::gap4 : 0),
            L::Item::fixed (92,  9, T::gap5),
            L::Item::fixed (82, 10, T::gap4),
            L::Item::fixed (62, 10, T::gap4),
            L::Item::fixed (58,  4, T::gap6),
            L::Item::flexible (0, 0, 1.0f, 1, 0),
        };
        static_assert (pNumItems == 13, "project toolbar item count mismatch");
        const auto cells = L::columns (projectToolbarBounds.reduced (9, 6), items);

        auto place = [&cells] (juce::Component& c, int idx)
        {
            const auto cell = cells[(size_t) idx];
            c.setVisible (! cell.isEmpty());
            c.setBounds (cell);
        };
        projectToolbarLabelBounds  = cells[(size_t) pLabel];
        projectTempoLabelBounds    = cells[(size_t) pBpm].withHeight (9);
        projectKeyLabelBounds      = cells[(size_t) pKey].withHeight (9);
        projectToolbarStatusBounds = cells[(size_t) pStatus];
        place (masterBpm,          pBpm);
        if (masterBpm.isVisible()) masterBpm.setBounds (cells[(size_t) pBpm].withTrimmedTop (9));
        place (tapTempoButton,     pTap);
        place (masterKey,          pKey);
        if (masterKey.isVisible())
        {
            auto keyCell = cells[(size_t) pKey].withTrimmedTop (9);
            masterKeyModeButton.setVisible (keyCell.getWidth() >= 80);
            masterKeyModeButton.setBounds (masterKeyModeButton.isVisible() ? keyCell.removeFromRight (36) : juce::Rectangle<int>());
            masterKey.setBounds (keyCell);
        }
        else { masterKeyModeButton.setVisible (false); masterKeyModeButton.setBounds ({}); }
        place (keyLockAllButton,   pKeyLock);
        place (hostSync,           pClock);
        place (beatSync,           pGrid);
        place (masterDeckButton,   pMaster);
        place (syncAllDecksButton, pSyncAll);
        place (automixButton,      pAuto);
        place (safeModeButton,     pSafe);
        place (metronomeButton,    pClick);
        masterKeyLabel.setVisible (false);
        masterKeyLabel.setBounds ({});
    }

    // The former project dashboard is folded into the one top bar. Both controls
    // retain their native attachments and direct manipulation; only their visual
    // container changed.
    if (! tempoChipBounds.isEmpty())
    {
        namespace T = stemdeck::tokens;
        // A row of hit-sized controls under one line of labels ("Tempo", "Key").
        auto musicalState = tempoChipBounds.reduced (T::gap3, 0).withTrimmedTop (T::gap10);
        musicalState = musicalState.withSizeKeepingCentre (musicalState.getWidth(), T::hitMin);
        // Readout, then - and + side by side, each a full hit target. Stacked they
        // were 12 px tall.
        auto bpmCell = musicalState.removeFromLeft (T::tempoReadoutWidth + 2 * T::hitMin + T::gap1);
        musicalState.removeFromLeft (T::gap4);
        masterBpm.setVisible (true);
        masterBpm.setBounds (bpmCell);
        masterKey.setVisible (true);
        masterKeyModeButton.setVisible (musicalState.getWidth() >= 80);
        masterKeyModeButton.setBounds (masterKeyModeButton.isVisible()
                                           ? musicalState.removeFromRight (T::hitMin + T::gap6) : juce::Rectangle<int>());
        if (masterKeyModeButton.isVisible()) musicalState.removeFromRight (T::gap1);
        masterKey.setBounds (musicalState);
    }

    // Everything that used to open in a row here is on the Tools page now.
    for (auto* c : { (juce::Component*) &standaloneWorkflowGuide, (juce::Component*) &rbxExportButton, (juce::Component*) &rbxImportButton,
                     (juce::Component*) &saveProjButton, (juce::Component*) &openProjButton, (juce::Component*) &talkoverButton,
                     (juce::Component*) &pluginHostStatus, (juce::Component*) &pluginChainSelector, (juce::Component*) &pluginSelector,
                     (juce::Component*) &loadPluginButton, (juce::Component*) &clearChainButton, (juce::Component*) &scanPluginsButton,
                     (juce::Component*) &reloadPluginCacheButton, (juce::Component*) &pluginHostMessage, (juce::Component*) &sattariFxButton })
    { c->setVisible (false); c->setBounds ({}); }

    // Recording safety remains global, but a compact console bar gives the actual
    // workspace priority. Placing it before asset sidebars keeps the clock and
    // health telemetry aligned across every surface.
    recordingHealthBar.setVisible (false);
    recordingHealthBar.setBounds ({});

    const int workspaceTop = area.getY();   // first row every surface may use
    const bool assetWorkspace = browserVisible || libraryVisible;
    performanceCoachBounds = {};
    performanceFlowButton.setVisible (false);
    performanceFlowButton.setBounds ({});
    for (auto& button : sceneButtons) { button.setVisible (false); button.setBounds ({}); }
    if (! assetWorkspace && ! pianoRollButton.getToggleState() && ! mixerButton.getToggleState())
    {
        performanceCoachBounds = area.removeFromTop (38);
        auto actions = performanceCoachBounds.reduced (8, 4);
        performanceFlowButton.setVisible (true);
        performanceFlowButton.setBounds (actions.removeFromRight (58));
        for (int scene = MainPluginProcessor::numPerformanceScenes; --scene >= 0;)
        {
            actions.removeFromRight (4);
            auto& button = sceneButtons[(size_t) scene];
            button.setVisible (true);
            button.setBounds (actions.removeFromRight (36));
        }
        area.removeFromTop (4);
    }
    if (browserVisible)
    {
        const int browserWidth = juce::jlimit (340, 520, area.getWidth() * 31 / 100);
        auto browserCol = area.removeFromLeft (browserWidth);
        browserPanelBounds = browserCol;
        area.removeFromLeft (12);
        browserCol.reduce (12, 12);
        browserTitleBounds = browserCol.removeFromTop (58);
        browserCol.removeFromTop (stemdeck::tokens::gap5);
        auto browserHeader = browserCol.removeFromTop (36);
        browserHomeButton.setBounds (browserHeader.removeFromLeft (64).reduced (0, 3));
        browserHeader.removeFromLeft (5);
        browserUpButton.setBounds (browserHeader.removeFromLeft (48).reduced (0, 3));
        browserHeader.removeFromLeft (8);
        browserPathLabel.setBounds (browserHeader);
        browserCol.removeFromTop (5);

        browserFilesLabel.setBounds (browserCol.removeFromTop (18));
        const int reservedForPlugins = juce::jmin (260, juce::jmax (154, browserCol.getHeight() * 43 / 100));
        auto fileArea = browserCol.removeFromTop (juce::jmax (90, browserCol.getHeight() - reservedForPlugins));
        if (fileBrowser != nullptr)
            fileBrowser->setBounds (fileArea);

        browserCol.removeFromTop (stemdeck::tokens::gap5);
        browserPluginsLabel.setBounds (browserCol.removeFromTop (18));
        auto pluginSearchRow = browserCol.removeFromTop (31);
        explorePluginScanButton.setBounds (pluginSearchRow.removeFromRight (58));
        pluginSearchRow.removeFromRight (stemdeck::tokens::gap4);
        explorePluginSearch.setBounds (pluginSearchRow);
        browserCol.removeFromTop (stemdeck::tokens::gap4);
        explorePluginList.setBounds (browserCol);
    }
    else if (libraryVisible && libraryView != nullptr)
    {
        browserPanelBounds = browserTitleBounds = {};
        // Sets is a primary workspace. Giving it the whole stage activates its
        // wide preparation table, persistent Up Next rail and explicit A-D live
        // targets instead of leaving most of the window as dead canvas.
        // Like every Blocks page: everything under the header, edge to edge, so
        // its black action bar sits on the window's bottom edge.
        libraryView->setBounds (getLocalBounds().withTop (headerBarBounds.getBottom()));
    }
    else
    {
        browserPanelBounds = browserTitleBounds = {};
    }

    // "LIVE MIXER / STEM DECKS" section title removed (mockup has no such label).
    liveMixerLabel.setBounds ({});
    liveMixerLabel.setVisible (false);
    area.removeFromTop (2);

    // Deck row gets a fixed band; the arrangement below takes ALL remaining height
    // (so it is large and grows as the window resizes).
    // ── Four decks side by side, horizontally ───────────────────────────────────
    // Equal-width columns across the full band. The band is deliberately tall (52%
    // of the remaining height) so the waveform — which claims the flexible middle of
    // each column — gets real height instead of the old ~40px sliver. The focused
    // deck is marked with an accent edge rather than a different size, so the four
    // decks stay lined up.
    // Strips must exist before we assign bounds — resized() runs before the first
    // timer tick (and does, on construction).
    refreshChannelStrips();

    // The perform screen is now three fixed-purpose bands, so allocate explicitly
    // rather than by percentage. The master band and the pad strip take what they
    // need and the CHANNELS take everything else — they are the point of this
    // screen, and under the old 52% rule they were capped while a footer grew.
    bool anyPadAssigned = false;
    for (int pad = 0; pad < PadBank::numPads; ++pad)
        anyPadAssigned = anyPadAssigned
                      || processorRef.getPadPath (pad).isNotEmpty();

    const bool compactHeight = getHeight() < 700;
    // Library/Explore keeps a compact pad dock visible.  Previously opening the
    // source browser removed every pad target, making the advertised "drag a row
    // to a deck or pad" workflow impossible without changing screens mid-drag.
    const int kPadStripH = assetWorkspace ? 42
                                          : (! anyPadAssigned ? 0
                                                               : (compactHeight ? 62 : 124));
    const int reservedBelow = kPadStripH + stemdeck::tokens::gap6 * 2;
    // Source workspaces share the window with a full library/browser column and
    // use monitor-style deck controls, so they can safely contract further than
    // the hands-on Perform surface. Keeping Perform's 378px floor here pushed the
    // master strip and pad targets below shorter laptop windows.
    // At the supported 1024x630 floor, the old 378px minimum consumed more than
    // the entire remaining height once the master and pad bands were reserved,
    // clipping both bands below the window. Compact mode keeps every live control
    // reachable and lets LayoutStack shed low-priority deck chrome first.
    const int deckMinH = juce::jmin (assetWorkspace ? 260 : (compactHeight ? 245 : 378),
                                    juce::jmax (120, area.getHeight() - reservedBelow - 10));
    auto decksArea = area.removeFromTop (juce::jmax (deckMinH, area.getHeight() - reservedBelow));
    const int deckGap = 10;
    // EVERY channel is a box of the same size in one row — a deck shows its stem
    // panel, an input/instrument shows its own body. Same frame, different content
    // (spec §2.1); that consistency is the point of the channel model.
    // The processor deliberately keeps four compatibility deck slots alive. The
    // performance surface presents MUSICAL SOURCES, not those implementation
    // containers: an untouched deck is absent until content lands on it or the user
    // explicitly chooses Add Source > DJ Deck.
    std::array<int, kMaxChannels> channelIndexForColumn {};
    channelIndexForColumn.fill (-1);
    int visibleChannelCount = 0;
    for (int channel = 0; channel < processorRef.getNumChannels(); ++channel)
    {
        const auto type = processorRef.getChannelType (channel);
        const int slot = processorRef.getChannelSlot (channel);
        const bool show = type != ChannelType::trackDeck
                       || (juce::isPositiveAndBelow (slot, MainPluginProcessor::numDecks)
                           && isDeckPresented (slot));
        if (show && visibleChannelCount < kMaxChannels)
            channelIndexForColumn[(size_t) visibleChannelCount++] = channel;
    }
    const int totalColumns = juce::jmax (1, visibleChannelCount);

    const bool showEmptyInvitation = visibleChannelCount == 0
                                  && ! assetWorkspace && ! masterFocused;
    emptySessionBounds = showEmptyInvitation ? decksArea.reduced (32, 20)
                                             : juce::Rectangle<int>();
    emptyAddSourceButton.setVisible (showEmptyInvitation);
    if (showEmptyInvitation)
    {
        auto centre = emptySessionBounds.withSizeKeepingCentre (
            juce::jmin (460, emptySessionBounds.getWidth()),
            juce::jmin (260, emptySessionBounds.getHeight()));
        emptyAddSourceButton.setBounds (
            centre.withSizeKeepingCentre (76, 76).translated (0, -28));
    }
    else
        emptyAddSourceButton.setBounds ({});

    // Channel list order is user-editable. A removed channel can leave a later
    // TrackDeck after one or more inputs, so list index and permanent deck slot
    // are not interchangeable. Build both directions once and use them for every
    // geometry/focus decision below.
    std::array<int, kMaxChannels> deckSlotForColumn {};
    std::array<int, MainPluginProcessor::numDecks> columnForDeckSlot {};
    deckSlotForColumn.fill (-1);
    columnForDeckSlot.fill (-1);
    for (int col = 0; col < visibleChannelCount; ++col)
    {
        const int channel = channelIndexForColumn[(size_t) col];
        if (processorRef.getChannelType (channel) == ChannelType::trackDeck)
        {
            const int slot = processorRef.getChannelSlot (channel);
            if (juce::isPositiveAndBelow (slot, MainPluginProcessor::numDecks))
            {
                deckSlotForColumn[(size_t) col] = slot;
                columnForDeckSlot[(size_t) slot] = col;
            }
        }
    }

    // Always-visible "+" tile at the end of the row, so the channel model is
    // discoverable in the layout instead of hidden behind a toolbar button.
    addChannelTileBounds = {};
    if (! masterFocused && visibleChannelCount > 0
        && processorRef.getNumChannels() < MainPluginProcessor::getMaxChannels()
        && decksArea.getWidth() > 400)
    {
        addChannelTileBounds = decksArea.removeFromRight (58);
        decksArea.removeFromRight (deckGap);
    }

    // ── Column widths: an idle channel is a drop target, not a cockpit ───────
    // Equal widths (the previous rule) meant an empty channel claimed as much of
    // the row as a channel you were actually mixing on. With one track loaded and
    // three empty, three quarters of the perform surface was dashed rectangle
    // while the working channel's EQ knobs were squeezed to ~16px.
    //
    // An idle TRACK DECK now takes a narrow fixed column — enough for its header
    // and a legible drop target — and hands the difference to the channels doing
    // work. Input and MIDI-instrument channels are never "idle": they carry live
    // meters, so they always count as active.
    const int kIdleColumnW = totalColumns <= 6 ? 132 : totalColumns <= 8 ? 78 : 60;
    // A channel strip stops becoming more usable past roughly this width — its
    // controls just stretch. Without a cap, one loaded channel beside three idle
    // ones ballooned to ~1130px and gave itself a 610px-wide PLAY button, which
    // is the same "space in the wrong place" failure as the footer, inverted.
    constexpr int kMaxChannelW = 720;

    int idleCols = 0;
    for (int col = 0; col < totalColumns; ++col)
        if (const int slot = deckSlotForColumn[(size_t) col]; slot >= 0 && ! deckHasContent (slot))
            ++idleCols;

    const int totalGaps  = deckGap * juce::jmax (0, totalColumns - 1);
    const int avail      = decksArea.getWidth() - totalGaps;
    const int activeCols = totalColumns - idleCols;

    // Dense sessions remain entirely represented. Up to eight channels preserve
    // performance-sized controls; larger routing sessions progressively become
    // monitor strips rather than silently dropping channels 5..N.
    const int minChannelW = totalColumns <= 6 ? 120 : totalColumns <= 8 ? 104 : 44;
    int activeW = juce::jlimit (minChannelW, kMaxChannelW,
                                juce::jmax (minChannelW, avail / juce::jmax (1, totalColumns)));
    int idleW   = activeW;

    if (totalColumns > 8)
    {
        activeW = idleW = juce::jmax (minChannelW, avail / juce::jmax (1, totalColumns));
    }
    else if (idleCols > 0 && activeCols > 0)
    {
        const int candidate = (avail - idleCols * kIdleColumnW) / activeCols;
        if (candidate > kIdleColumnW)
        {
            activeW = juce::jlimit (minChannelW, kMaxChannelW, candidate);
            // Hand any slack left by the cap back to the idle columns, so a capped
            // row still fills the width instead of trailing dead space.
            idleW = juce::jlimit (kIdleColumnW, activeW,
                                  (avail - activeCols * activeW) / juce::jmax (1, idleCols));
        }
    }

    // Focus hierarchy: the channel under the user's hands receives the detail
    // width; loaded peers collapse to monitoring strips. Targets are eased at
    // the UI timer below, using the reference's 220 ms drawer duration.
    std::array<int, kMaxChannels> widthTargets {};
    int otherActiveW = activeW;
    int focusW = activeW;
    int focusedColumn = -1;
    for (int col = 0; col < visibleChannelCount; ++col)
        if (channelIndexForColumn[(size_t) col] == focusedChannelIndex && ! masterFocused)
        {
            focusedColumn = col;
            break;
        }
    const bool focusedIsActive = focusedColumn >= 0
                              && (deckSlotForColumn[(size_t) focusedColumn] < 0
                                  || deckHasContent (deckSlotForColumn[(size_t) focusedColumn]));
    if (focusedIsActive && activeCols > 1 && totalColumns <= 8)
    {
        const int otherCount = activeCols - 1;
        const int peerMin = juce::jmin (activeW, totalColumns <= 6 ? 180 : 132);
        otherActiveW = peerMin;
        focusW = juce::jlimit (activeW, kMaxChannelW,
                              juce::jmax (activeW,
                                  avail - idleCols * idleW - otherCount * peerMin));
    }
    for (int col = 0; col < totalColumns; ++col)
    {
        const int deckSlot = deckSlotForColumn[(size_t) col];
        const bool idle = deckSlot >= 0 && ! deckHasContent (deckSlot);
        const bool focused = col == focusedColumn;
        widthTargets[(size_t) col] = idle ? idleW
                                  : focused ? focusW : otherActiveW;
        // Input monitors keep live meters and click-to-focus without claiming a full editor column.
        if (! focused && deckSlot < 0
            && processorRef.getChannelType (channelIndexForColumn[(size_t) col]) == ChannelType::input)
            widthTargets[(size_t) col] = juce::jmin (widthTargets[(size_t) col], 132);
        if (focusMode)
            widthTargets[(size_t) col] = focused
                                      ? juce::jmax (1, avail - (totalColumns - 1))
                                      : 1;
        deckWidthTarget[(size_t) col] = (float) widthTargets[(size_t) col];
        // A recovery popup runs its own modal loop while persisted audio finishes
        // loading. Animating old empty-deck widths toward newly loaded widths in
        // that loop can freeze several incompatible geometries on screen. Startup
        // and recovery therefore snap; normal focus changes still get the 220 ms
        // motion once the user has made the recovery decision.
        if (! recoveryDecisionMade || cpuPressureMode
            || deckWidthCurrent[(size_t) col] <= 0.0f)
            deckWidthCurrent[(size_t) col] = deckWidthTarget[(size_t) col];
    }

    const auto columnWidth = [this] (int col)
    {
        return juce::jmax (1, (int) std::round (deckWidthCurrent[(size_t) col]));
    };

    // Centre the row when the caps leave it narrower than the band, then resolve
    // immutable per-column rectangles. Both deck-slot UIs and typed channel
    // strips consume this same map, so interleaved channel types cannot overlap.
    {
        int used = totalGaps;
        for (int c = 0; c < totalColumns; ++c) used += columnWidth (c);
        if (const int slack = decksArea.getWidth() - used; slack > 0)
            decksArea.removeFromLeft (slack / 2);
    }

    std::array<juce::Rectangle<int>, kMaxChannels> liveColumnBounds {};
    {
        auto scan = decksArea;
        for (int col = 0; col < totalColumns; ++col)
        {
            liveColumnBounds[(size_t) col] = scan.removeFromLeft (columnWidth (col));
            if (col < totalColumns - 1) scan.removeFromLeft (deckGap);
        }
    }

    for (int col = 0; col < visibleChannelCount; ++col)
        if (deckSlotForColumn[(size_t) col] < 0)
            if (const int channel = channelIndexForColumn[(size_t) col]; channel >= 0)
            if (auto* st = channelStrips[(size_t) channel].get())
            {
                if ((focusMode && col != focusedColumn) || masterFocused)
                {
                    st->setVisible (false);
                    st->setBounds ({});
                    continue;
                }
                st->setVisible (true);
                st->setAlpha (1.0f);
                st->setBounds (liveColumnBounds[(size_t) col]);
            }

    for (int deckIndex = 0; deckIndex < MainPluginProcessor::numDecks; ++deckIndex)
    {
        const int deckColumn = columnForDeckSlot[(size_t) deckIndex];
        if (deckColumn < 0)
        {
            // Channel removed — retire its strip entirely.
            setDeckDetailVisible (deckIndex, false);
            deckPanelBounds[(size_t) deckIndex]     = {};
            deckHeaderBounds[(size_t) deckIndex]    = {};
            deckCollapsedBounds[(size_t) deckIndex] = {};
            layoutDeckHeaderChips (deckIndex);   // clears the chip hit targets too
            if (auto* strip = deckStrips[(size_t) deckIndex].get()) { strip->setVisible (false); strip->setBounds ({}); }
            if (auto* w = deckWaves[(size_t) deckIndex].get())       { w->setVisible (false); w->setBounds ({}); }
            if (auto* r = deckWaveRegions[(size_t) deckIndex].get()) { r->setVisible (false); r->setBounds ({}); }
            continue;
        }

        const auto laneOuter = liveColumnBounds[(size_t) deckColumn];

        const int deckChannelIndex = deckColumn >= 0
                                   ? channelIndexForColumn[(size_t) deckColumn] : -1;
        const bool deckIsFocused = deckChannelIndex >= 0
                                && deckChannelIndex == focusedChannelIndex
                                && ! masterFocused;

        if ((focusMode && ! deckIsFocused) || masterFocused)
        {
            setDeckDetailVisible (deckIndex, false);
            deckPanelBounds[(size_t) deckIndex] = {};
            deckHeaderBounds[(size_t) deckIndex] = {};
            deckCollapsedBounds[(size_t) deckIndex] = {};
            layoutDeckHeaderChips (deckIndex);
            if (auto* strip = deckStrips[(size_t) deckIndex].get())
            {
                strip->setVisible (false);
                strip->setBounds ({});
            }
            if (auto* wave = deckWaves[(size_t) deckIndex].get())
            {
                wave->setVisible (false);
                wave->setBounds ({});
            }
            if (auto* region = deckWaveRegions[(size_t) deckIndex].get())
            {
                region->setVisible (false);
                region->setBounds ({});
            }
            continue;
        }

        const bool loaded = deckHasContent (deckIndex);
        const bool collapsed = loaded && ! deckIsFocused;
        if (collapsed)
        {
            // A secondary deck is still a live channel, not a 58 px title chip
            // floating over an empty column. Keep its full-height monitor,
            // transport, waveform and essential mix controls available.
            const auto stripBounds = laneOuter;
            deckPanelBounds[(size_t) deckIndex] = stripBounds;
            deckTabStripBounds[(size_t) deckIndex] = {};
            deckTabPanelBounds[(size_t) deckIndex] = {};
            deckStemFxBounds[(size_t) deckIndex] = {};
            layoutCollapsedDeck (deckIndex, stripBounds);
            if (auto* region = deckWaveRegions[(size_t) deckIndex].get())
            {
                region->setVisible (false);
                region->setBounds ({});
            }
            if (auto* strip = deckStrips[(size_t) deckIndex].get())
            {
                strip->setVisible (false);
                strip->setBounds ({});
            }
            continue;
        }

        deckCollapsedBounds[(size_t) deckIndex] = {};
        if (auto* wave = deckWaves[(size_t) deckIndex].get())
            wave->setVerticalTimeMode (false);
        setDeckDetailVisible (deckIndex, loaded);
        deckPanelBounds[(size_t) deckIndex] = laneOuter;
        auto lane = laneOuter.reduced (10, 10);

        auto& controls = deckControls[(size_t) deckIndex];

        // Header strip: two rows (identity, then numerics) — see layoutDeckHeaderChips.
        auto headerStrip = lane.removeFromTop (38);
        deckHeaderBounds[(size_t) deckIndex] = headerStrip;
        layoutDeckHeaderChips (deckIndex);   // hit targets — geometry belongs here, not in paint()
        lane.removeFromTop (6);

        // Progressive disclosure: an empty channel is a large, calm load target,
        // not a disabled copy of the entire performance surface. The waveform
        // owns the whole body and opens the chooser on click. Once audio lands,
        // resized() runs again and reveals the complete deck in place.
        if (! loaded)
        {
            deckStemBounds[(size_t) deckIndex]    = {};
            deckTabStripBounds[(size_t) deckIndex] = {};
            deckTabPanelBounds[(size_t) deckIndex] = {};
            deckStemFxBounds[(size_t) deckIndex] = {};
            controls.play.setVisible (false); controls.play.setBounds ({});
            controls.cue .setVisible (false); controls.cue .setBounds ({});

            if (auto* region = deckWaveRegions[(size_t) deckIndex].get())
            {
                region->setVisible (false);
                region->setBounds ({});
            }
            if (auto* wave = deckWaves[(size_t) deckIndex].get())
            {
                wave->setVisible (true);
                // RECESSED tier. An idle channel is an invitation, not a subject:
                // letting the drop target fill its whole column made three empty
                // channels the heaviest thing on the screen. Cap and centre it so
                // the column can still absorb layout slack without the emptiness
                // shouting louder than the channel actually playing.
                wave->setAlpha (0.72f);
                wave->setBounds (lane.reduced (2, 2)
                                     .withSizeKeepingCentre (juce::jmin (lane.getWidth() - 4, 210),
                                                             juce::jmin (lane.getHeight() - 4, 260)));
            }
            continue;
        }

        controls.play.setVisible (true);
        controls.cue .setVisible (true);

        // ---- Deck lane: ONE priority stack, top to bottom ----------------------
        //
        // This was a bottom-up chain of removeFromBottom(<literal>) with the
        // waveform silently inheriting whatever was left. The chrome below the
        // waveform is ~311px fixed, so at the 378px minimum band height the
        // waveform got 67px — about 17px per stem lane — and the stem-coloured
        // waveform, the Tier-1 differentiator, collapsed into four flat bars.
        // Chrome took 82% of the deck exactly when space was scarce.
        //
        // Now every row declares a floor, a preferred size and a priority, and
        // LayoutStack shrinks the LOWEST priority first. The waveform has the
        // highest priority AND a hard floor, so the chrome gives up its slack
        // before the waveform gives up anything. Same 378px band now yields a
        // ~123px waveform with every row still present.
        constexpr int kLabelHeadroom = 13;   // matches drawAbove()'s -13 offset
        const int wellH = [tab = controls.activeToolTab]
        {
            switch (tab)
            {
                case DeckControls::TabCue:  return 24 + 2 + 18;                    // cues + intro/outro
                case DeckControls::TabLoop: return 22 + 2 + 20 + 2 + 16;           // three rows
                case DeckControls::TabFx:   return kLabelHeadroom + 52;            // DR/BA/MU/VO headers
                case DeckControls::TabSync: return kLabelHeadroom + 22 + 2 + 20 + 2 + 18;
                // 38, not 30: the full-mix trim knob renders its value ("100") inside
                // its own bounds, and a shorter row silently drops that readout.
                case DeckControls::TabSrc:  return 24 + 2 + 38;
                default:                    return 66;
            }
        }();

        juce::Rectangle<int> tabContent, tabStrip, mixBand, transport, knobRow, statusRow;
        {
            namespace L = stemdeck::layout;
            namespace T = stemdeck::tokens;

            // The waveform's floor. Below this the four stem columns cannot show
            // envelope structure and the display stops carrying information.
            const int kWaveFloor = compactHeight ? 78 : 110;

            enum { dTransport, dWave, dKnobs, dMix, dTabStrip, dTabContent, dStatus, dNumRows };
            const std::vector<L::Item> rowSpec {
                // Put transport next to track identity, before the waveform. Its
                // position stays predictable as the musical content grows.
                L::Item::fixed    (compactHeight ? 30 : 36, /*pri*/ 9, compactHeight ? 3 : T::gap6),
                // Signature row: highest priority and a hard floor, but it ASKS for
                // only its floor and then grows into whatever is left over. Asking
                // for a large preferred size instead would squeeze the chrome even
                // on a roomy window — that cost the CUE tab its intro/outro row at
                // 1680x1050, where there was plenty of space for both.
                L::Item::flexible (kWaveFloor, kWaveFloor, 1.0f, /*pri*/ 10, compactHeight ? 2 : T::gap5),
                L::Item::flexible (compactHeight ? 24 : 32, 46, 0.0f, /*pri*/ 7, compactHeight ? 2 : T::gap5),
                L::Item::flexible (compactHeight ? 44 : 62, 78, 0.0f, /*pri*/ 8, compactHeight ? 3 : T::gap6),
                L::Item::fixed    (compactHeight ? 26 : 32, /*pri*/ 9, compactHeight ? 2 : T::gap2),
                // The tab well shrinks to its first row (the 8 hot cues) before
                // anything else is sacrificed — losing cues beats losing the wave.
                L::Item::flexible (26, juce::jmax (52, wellH) + 2 * T::gap2, 0.0f, /*pri*/ 4, compactHeight ? 2 : T::gap3),
                L::Item::fixed    (13, /*pri*/ 1, 0),
            };
            jassert ((int) rowSpec.size() == dNumRows);

            const auto r = L::rows (lane, rowSpec);
            lane       = r[dWave];        // the waveform region owns what it won
            knobRow    = r[dKnobs];
            transport  = r[dTransport];
            mixBand    = r[dMix].isEmpty() ? juce::Rectangle<int>()
                                           : r[dMix].withTrimmedTop (kLabelHeadroom + 1);
            tabStrip   = r[dTabStrip];
            tabContent = r[dTabContent];
            statusRow  = r[dStatus];
        }

        // Status row (key / stem provider status).
        if (! statusRow.isEmpty())
        {
            controls.keyInfo.setVisible (true); controls.stemStatus.setVisible (true);
            controls.keyInfo   .setBounds (statusRow.removeFromLeft (statusRow.getWidth() / 2));
            controls.stemStatus.setBounds (statusRow);
        }
        else
        {
            controls.keyInfo.setVisible (false);   controls.keyInfo.setBounds ({});
            controls.stemStatus.setVisible (false); controls.stemStatus.setBounds ({});
        }

        // Toolbox content (the active tab's controls render here).
        // Reference §3: the panel is min-height 52 and GROWS to fit its content, so
        // size the well to the active tab instead of forcing all five into one height.
        deckTabPanelBounds[(size_t) deckIndex] = tabContent;
        if (! tabContent.isEmpty())
            tabContent = tabContent.reduced (stemdeck::tokens::gap2);   // the well's own padding

        // Action tray: this page is "All tools", so it offers all of them.
        // Internal tab ids stay stable so saved sessions and tests remain compatible.
        deckTabStripBounds[(size_t) deckIndex] = tabStrip;
        if (! tabStrip.isEmpty())
        {
            auto seg = tabStrip.reduced (stemdeck::tokens::gap2);
            for (auto& tab : controls.toolTabs) { tab.setVisible (false); tab.setBounds ({}); }
            static constexpr int order[5] = {
                DeckControls::TabCue, DeckControls::TabLoop,
                DeckControls::TabSrc, DeckControls::TabFx, DeckControls::TabSync };
            constexpr int count = 5;
            const int tw = seg.getWidth() / count;
            for (int pos = 0; pos < count; ++pos)
            {
                const int t = order[pos];
                auto cell = seg.removeFromLeft (pos == count - 1 ? seg.getWidth() : tw);
                controls.toolTabs[(size_t) t].setVisible (true);
                controls.toolTabs[(size_t) t].setBounds (
                    cell.withTrimmedRight (pos == count - 1 ? 0 : stemdeck::tokens::gap2));
            }
        }
        else
        {
            for (auto& tab : controls.toolTabs) { tab.setVisible (false); tab.setBounds ({}); }
        }

        // Mix band: EQ knobs (left) + VOL / FADER / PITCH vertical faders (right).
        {
            const int faderColW = 32, fgap = 4;
            auto fadersCol = mixBand.removeFromRight (faderColW * 3 + fgap * 2);
            auto eqArea = mixBand.withTrimmedRight (8);
            const int eqW = juce::jmax (26, eqArea.getWidth() / 4);
            // Label headroom was already reserved above. Repeating it as inner
            // padding made compact controls render as dots instead of knobs.
            controls.low   .setBounds (eqArea.removeFromLeft (eqW).reduced (5, 2));
            controls.mid   .setBounds (eqArea.removeFromLeft (eqW).reduced (5, 2));
            controls.high  .setBounds (eqArea.removeFromLeft (eqW).reduced (5, 2));
            controls.filter.setBounds (eqArea.removeFromLeft (eqW).reduced (5, 2));
            controls.volume.setBounds (fadersCol.removeFromLeft (faderColW).reduced (3, 2));
            fadersCol.removeFromLeft (fgap);
            controls.fader .setBounds (fadersCol.removeFromLeft (faderColW).reduced (3, 2));
            fadersCol.removeFromLeft (fgap);
            controls.pitch .setBounds (fadersCol.reduced (3, 2));
        }

        // Transport row — PLAY + CUE + 3 tiny CF-assign buttons on the right
        {
            auto cfCol = transport.removeFromRight (54);
            transport.removeFromRight (4);
            const int cfW = cfCol.getWidth() / 3;
            for (int s = 0; s < 3; ++s)
                controls.cfSideBtns[(size_t) s].setBounds (cfCol.removeFromLeft (cfW).reduced (1, 3));
            controls.play.setBounds (transport.removeFromLeft (juce::jmin (68, transport.getWidth())).reduced (1, 0));
            transport.removeFromLeft (4);
            controls.cue .setBounds (transport.removeFromLeft (juce::jmin (76, transport.getWidth())).reduced (1, 0));
        }

        // ── Waveform + stem gain (§2/§3) ─────────────────────────────────────────
        // Loaded deck: the two-zone WaveformRegion fills the lane and the stem gain
        // knobs dock DIRECTLY UNDER their columns (vocal knob under the vocal column).
        // Empty deck: the flat WaveformDisplay is the drop CTA and the old stem cells
        // stay as the labelled mini-fader strip.
        auto* region = deckWaveRegions[(size_t) deckIndex].get();
        auto* wave   = deckWaves[(size_t) deckIndex].get();

        if (loaded && region != nullptr)
        {
            deckStemBounds[(size_t) deckIndex] = {};                 // no painted cells
            region->setVisible (true);
            region->setBounds (lane);
            if (wave) { wave->setVisible (false); wave->setBounds ({}); }

            // Dock a knob under each column. Column order is VOX/DRM/BAS/OTH; the stem
            // lanes are vocals/drums/bass/music.
            const int colToLane[4] = { DeckPlayer::vocalsStem, DeckPlayer::drumsStem,
                                       DeckPlayer::bassStem,   DeckPlayer::musicStem };
            const auto cols = region->columnRects();
            for (int c = 0; c < 4; ++c)
            {
                const auto cr = cols[(size_t) c].translated (region->getX(), 0);
                const int sz = juce::jmin (40, juce::jmin (cr.getWidth(), knobRow.getHeight()));
                auto& knob = controls.stemGains[(size_t) colToLane[c]];
                knob.setVisible (true);
                knob.setBounds (juce::Rectangle<int> (cr.getX(), knobRow.getY(), cr.getWidth(), knobRow.getHeight())
                                    .withSizeKeepingCentre (sz, sz));
            }
            controls.reverbMix.setVisible (false); controls.reverbMix.setBounds ({});   // reverb -> FX tab
        }
        else
        {
            // Fallback: a loaded deck with no WaveformRegion. The stem strip needs
            // more height than the docked-knob row, so reclaim that row — the two
            // are adjacent, so their union is exactly the space both would occupy.
            auto stemAvailable = knobRow.isEmpty() ? lane : lane.getUnion (knobRow);

            // Empty deck: djay-Pro cells — DRUMS/BASS/MUSIC/VOCALS mini-faders + FX.
            auto stemStrip = stemAvailable.removeFromBottom (juce::jmin (72, stemAvailable.getHeight() / 2));
            deckStemBounds[(size_t) deckIndex] = stemStrip;
            const int cellW = juce::jmax (28, stemStrip.getWidth() / 5);
            auto cells = stemStrip;
            for (int s = 0; s < 4; ++s)
            {
                auto cell = cells.removeFromLeft (cellW).reduced (3, 2);
                cell.removeFromTop (13);
                auto& knob = controls.stemGains[(size_t) (DeckPlayer::drumsStem + s)];
                knob.setVisible (true);
                knob.setBounds (cell.reduced (2, 0));
            }
            auto fxCell = cells.reduced (3, 2);
            fxCell.removeFromTop (13);
            fxCell.removeFromBottom (10);
            controls.reverbMix.setVisible (true);
            controls.reverbMix.setBounds (fxCell.reduced (2, 0));
            stemAvailable.removeFromBottom (stemdeck::tokens::gap5);

            if (region) { region->setVisible (false); region->setBounds ({}); }
            if (wave)   { wave->setVisible (true);     wave->setBounds (stemAvailable); }
        }

        // ---- Active toolbox tab content ----
        // The well shrinks under pressure and can shed entirely; skip the content
        // pass rather than laying controls out inside a zero-height rectangle.
        if (tabContent.isEmpty())
        {
            applyDeckToolTabVisibility (deckIndex);
            applyDeckControlWeights (deckIndex);
            continue;
        }

        switch (controls.activeToolTab)
        {
            case DeckControls::TabCue:
            {
                auto row = tabContent.removeFromTop (24);
                const int w = juce::jmax (12, row.getWidth() / 8);
                for (int c = 0; c < MainPluginProcessor::numHotCues; ++c)
                    controls.hotCues[(size_t) c].setBounds (row.removeFromLeft (w).reduced (1, 0));
                tabContent.removeFromTop (2);
                auto row2 = tabContent.removeFromTop (18);
                controls.introEndBtn  .setBounds (row2.removeFromLeft (row2.getWidth() / 2).reduced (1, 0));
                controls.outroStartBtn.setBounds (row2.reduced (1, 0));
                break;
            }
            case DeckControls::TabLoop:
            {
                // Row 1: IN / OUT / LOOP / 1/2 / x2 / Slip / Quantize
                auto r1 = tabContent.removeFromTop (22);
                const int bw = juce::jmax (22, r1.getWidth() / 7);
                controls.loopIn    .setBounds (r1.removeFromLeft (bw).reduced (1, 0));
                controls.loopOut   .setBounds (r1.removeFromLeft (bw).reduced (1, 0));
                controls.loopToggle.setBounds (r1.removeFromLeft (bw).reduced (1, 0));
                controls.loopHalf  .setBounds (r1.removeFromLeft (bw).reduced (1, 0));
                controls.loopDouble.setBounds (r1.removeFromLeft (bw).reduced (1, 0));
                controls.slipButton.setBounds (r1.removeFromLeft (bw).reduced (1, 0));
                controls.quantizeButton.setBounds (r1.reduced (1, 0));
                tabContent.removeFromTop (2);
                // Row 2: beat-roll buttons (1/4 1/2 1 2 4 8)
                auto r2 = tabContent.removeFromTop (20);
                const int rw = juce::jmax (12, r2.getWidth() / 6);
                for (int b = 0; b < 6; ++b)
                    controls.beatRollBtns[(size_t) b].setBounds (r2.removeFromLeft (rw).reduced (1, 0));
                tabContent.removeFromTop (2);
                // Row 3: beat-jump back/fwd
                auto r3 = tabContent.removeFromTop (16);
                const int jw = juce::jmax (10, r3.getWidth() / 8);
                for (int b = 3; b >= 0; --b)
                    controls.beatJumpBack[(size_t) b].setBounds (r3.removeFromLeft (jw).reduced (1, 0));
                for (int b = 0; b < 4; ++b)
                    controls.beatJumpFwd[(size_t) b].setBounds (r3.removeFromLeft (jw).reduced (1, 0));
                break;
            }
            case DeckControls::TabFx:
            {
                // Deck-wide FX knobs on the left. Reverb docks here for LOADED decks
                // (its stem-strip cell is retired when the waveform region is shown);
                // empty decks keep reverb in the stem cell, so skip it here.
                const int knobW = juce::jmin (46, tabContent.getWidth() / (loaded ? 7 : 6));
                if (loaded)
                {
                    controls.reverbMix.setVisible (true);
                    controls.reverbMix.setBounds (tabContent.removeFromLeft (knobW).reduced (3, 2));
                    tabContent.removeFromLeft (3);
                }
                controls.echoMix  .setBounds (tabContent.removeFromLeft (knobW).reduced (3, 2));
                tabContent.removeFromLeft (3);
                controls.macroKnob.setBounds (tabContent.removeFromLeft (knobW).reduced (3, 2));
                tabContent.removeFromLeft (6);

                // Per-stem FX grid: 4 columns (drums/bass/music/vocals) × 3 rows
                // (Filt / Send / Pitch). Column headers + row labels painted in paint().
                deckStemFxBounds[(size_t) deckIndex] = tabContent;
                auto grid = tabContent.reduced (0, 1);
                grid.removeFromTop (9);   // column-header strip (painted)
                const int colW = juce::jmax (18, grid.getWidth() / 4);
                auto filtRow  = grid.removeFromTop (grid.getHeight() / 3);
                auto sendRow  = grid.removeFromTop (grid.getHeight() / 2);
                auto pitchRow = grid;
                for (int s = 0; s < 4; ++s)
                {
                    controls.stemFilt[(size_t) s] .setBounds (filtRow.removeFromLeft (colW).reduced (2, 0));
                    controls.stemSend[(size_t) s] .setBounds (sendRow.removeFromLeft (colW).reduced (2, 0));
                    controls.stemPitch[(size_t) s].setBounds (pitchRow.removeFromLeft (colW).reduced (2, 0));
                }
                break;
            }
            case DeckControls::TabSync:
            {
                tabContent.removeFromTop (kLabelHeadroom);   // BPM / BEAT / DOWN labels
                auto r1 = tabContent.removeFromTop (22);
                const int w = juce::jmax (44, r1.getWidth() / 3);
                controls.bpm       .setBounds (r1.removeFromLeft (w).reduced (2, 1));
                controls.beatOffset.setBounds (r1.removeFromLeft (w).reduced (2, 1));
                controls.downbeat  .setBounds (r1.reduced (2, 1));
                tabContent.removeFromTop (2);
                auto r2 = tabContent.removeFromTop (20);
                const int cw = juce::jmax (44, r2.getWidth() / 3);
                controls.tempoInterpretation.setBounds (r2.removeFromLeft (cw).reduced (1, 0));
                controls.syncMode           .setBounds (r2.removeFromLeft (cw).reduced (1, 0));
                controls.keyTarget          .setBounds (r2.reduced (1, 0));
                tabContent.removeFromTop (2);
                auto r3 = tabContent.removeFromTop (18);
                controls.liveKey.setBounds (r3.removeFromLeft (r3.getWidth() / 2).reduced (1, 0));
                controls.keyLock.setBounds (r3.reduced (1, 0));
                break;
            }
            case DeckControls::TabSrc:
            {
                auto row = tabContent.removeFromTop (24);
                controls.load    .setBounds (row.removeFromLeft (juce::jmax (44, row.getWidth() * 22 / 100)).reduced (1, 0));
                controls.aiStems .setBounds (row.removeFromLeft (juce::jmax (60, row.getWidth() * 36 / 100)).reduced (1, 0));
                controls.loadStem.setBounds (row.removeFromLeft (juce::jmax (44, row.getWidth() * 38 / 100)).reduced (1, 0));
                controls.stemLane.setBounds (row.reduced (1, 0));
                tabContent.removeFromTop (2);
                // Full-mix trim knob (relocated from the old stem knob row) + audio→MIDI.
                controls.stemGains[(size_t) DeckPlayer::fullMixStem]
                    .setBounds (tabContent.removeFromLeft (46).reduced (2, 1));
                tabContent.removeFromLeft (4);
                controls.extractMidi.setBounds (tabContent.removeFromLeft (72).withHeight (22).translated (0, 4));
                tabContent.removeFromLeft (4);
                controls.extractDrums.setBounds (tabContent.removeFromLeft (80).withHeight (22).translated (0, 4));
                break;
            }
            default: break;
        }

        applyDeckToolTabVisibility (deckIndex);
        applyDeckControlWeights (deckIndex);
    }

    // The full deck already exposes transport, cues, loops, sync and key tools.
    // A second transport strip immediately below it duplicated those controls,
    // consumed vertical space, and left two competing places to perform the same
    // action. Keep DeckStrip available as a component/test seam, but retire the
    // duplicate from this assembled full-column surface.
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
        if (auto* strip = deckStrips[(size_t) i].get())
        {
            deckStripBounds[(size_t) i] = {};
            strip->setVisible (false);
            strip->setBounds ({});
        }

    area.removeFromTop (10);

    // The master and the tools have pages of their own (MainPluginEditor_MasterPages.cpp).
    hideStageDock();

    area.removeFromTop (stemdeck::tokens::gap6);


    // ── PERFORM footer: the performance pads ─────────────────────────────────
    // This strip used to be the arrangement-capture timeline. That put the
    // product's central claim — perform it, then edit it — in a footer, at the
    // smallest and least developed size on the screen, while the pads (a
    // hands-on perform control) were squeezed into a 24px collapsed header
    // beneath it. Both were in the wrong place.
    //
    // The arrangement now owns the whole ARRANGER surface (see the overlay block
    // below). The pads get the perform footer, at a size you can actually hit.
    {
        if (kPadStripH <= 0)
        {
            samplerLabel.setVisible (false); samplerLabel.setBounds ({});
            recordStatus.setVisible (false); recordStatus.setBounds ({});
            libraryMetaLabel.setVisible (false); libraryMetaLabel.setBounds ({});
            for (auto& pad : pads)
            {
                pad.trigger.setVisible (false); pad.trigger.setBounds ({});
                pad.load.setVisible (false); pad.load.setBounds ({});
                pad.gain.setVisible (false); pad.gain.setBounds ({});
            }
        }
        else if (assetWorkspace)
        {
            // Compact source-workspace dock: library/file rows can be dragged
            // directly onto any pad without leaving the screen. Loaded pads keep
            // their trigger face; empty pads expose a numbered drop target.
            auto padArea = area.removeFromTop (juce::jmin (area.getHeight(), kPadStripH));
            samplerLabel.setVisible (true);
            samplerLabel.setText ("DROP TO PADS", juce::dontSendNotification);
            samplerLabel.setBounds (padArea.removeFromLeft (94).reduced (2, 4));
            padArea.removeFromLeft (stemdeck::tokens::gap4);

            recordStatus.setVisible (false); recordStatus.setBounds ({});
            libraryMetaLabel.setVisible (false); libraryMetaLabel.setBounds ({});
            const int padGap = stemdeck::tokens::gap3;
            const int padW = juce::jmax (42,
                (padArea.getWidth() - padGap * (PadBank::numPads - 1)) / PadBank::numPads);
            for (int i = 0; i < PadBank::numPads; ++i)
            {
                auto cell = padArea.removeFromLeft (i == PadBank::numPads - 1
                                                      ? padArea.getWidth() : padW);
                if (i < PadBank::numPads - 1) padArea.removeFromLeft (padGap);
                auto& pad = pads[(size_t) i];
                const bool loaded = processorRef.getPadPath (i).isNotEmpty();
                pad.gain.setVisible (false); pad.gain.setBounds ({});
                pad.trigger.setVisible (loaded);
                pad.trigger.setBounds (loaded ? cell.reduced (1, 3) : juce::Rectangle<int>());
                pad.trigger.setTooltip ("Trigger Pad " + juce::String (i + 1)
                                        + "; drop audio here to replace it");
                pad.load.setVisible (! loaded);
                // The dock caption already explains the action. A short target
                // label remains legible at the supported 1024px window width.
                pad.load.setButtonText ("P" + juce::String (i + 1));
                pad.load.setTooltip ("Drop audio into Pad " + juce::String (i + 1));
                pad.load.setBounds (! loaded ? cell.reduced (1, 3) : juce::Rectangle<int>());
            }
        }
        else
        {
        samplerLabel.setText ("PERFORMANCE PADS", juce::dontSendNotification);
        samplerLabel.setVisible (true);
        recordStatus.setVisible (true);
        libraryMetaLabel.setVisible (true);
        padsCollapsed = ! anyPadAssigned;

        // Bounded: the pads are a footer, not the subject. Left unbounded they took
        // whatever the channels did not, and eight 200px pads with hollow centres is
        // the same low-density mistake the old SCOPE panel was making.
        auto padArea = area.removeFromTop (juce::jmin (area.getHeight(), kPadStripH));
        auto labelRow = padArea.removeFromTop (20);
        samplerLabel.setBounds (labelRow.removeFromLeft (150));
        labelRow.removeFromLeft (stemdeck::tokens::gap5);
        recordStatus.setBounds (labelRow.removeFromRight (190).reduced (2, 2));
        labelRow.removeFromRight (stemdeck::tokens::gap5);
        libraryMetaLabel.setBounds (labelRow);   // MIDI-learn / status feedback
        padArea.removeFromTop (stemdeck::tokens::gap4);

        // Pads are HERO-tier: one of the few things struck under pressure, so they
        // get real height rather than the leftover sliver they used to live in.
        const int padGap = stemdeck::tokens::gap5;
        const int padW = juce::jmax (72,
            (padArea.getWidth() - padGap * (PadBank::numPads - 1)) / PadBank::numPads);
        for (int i = 0; i < PadBank::numPads; ++i)
        {
            auto cell = padArea.removeFromLeft (padW);
            if (i < PadBank::numPads - 1)
                padArea.removeFromLeft (padGap);

            if (padsCollapsed)
            {
                // Before the first sample is loaded, eight full blank pads are
                // wasted stage space. Present a compact eight-slot loading dock;
                // assigning any sample expands the playable pad bank immediately.
                pads[(size_t) i].trigger.setVisible (false);
                pads[(size_t) i].trigger.setBounds ({});
                pads[(size_t) i].gain.setVisible (false);
                pads[(size_t) i].gain.setBounds ({});
                pads[(size_t) i].load.setVisible (true);
                pads[(size_t) i].load.setButtonText (juce::String (i + 1) + "  Load");
                pads[(size_t) i].load.setBounds (cell.reduced (1, 2));
                continue;
            }

            pads[(size_t) i].load.setButtonText ("Load");

            for (juce::Component* c : { (juce::Component*) &pads[(size_t) i].trigger,
                                        (juce::Component*) &pads[(size_t) i].load,
                                        (juce::Component*) &pads[(size_t) i].gain })
                c->setVisible (true);

            // The trigger keeps the bulk; load/gain are recessed beneath it.
            auto top = cell.removeFromTop (juce::jmax (28, cell.getHeight() * 64 / 100));
            pads[(size_t) i].trigger.setBounds (top.reduced (1, 1));
            cell.removeFromTop (stemdeck::tokens::gap1);
            pads[(size_t) i].load.setBounds (cell.removeFromLeft (cell.getWidth() * 42 / 100).reduced (1, 0));
            cell.removeFromLeft (stemdeck::tokens::gap2);
            pads[(size_t) i].gain.setBounds (cell.reduced (1, 0));
        }
        }
    }

    // Piano-roll / mixer overlays cover the decks + footer when toggled on.
    // Anchor to the workspace top so the header stays visible at every size.
    // Taking it from channel A's panel left a 252px guess when A was not on screen.
    const auto overlay = getLocalBounds().withTop (workspaceTop).reduced (stemdeck::tokens::gap9, 6);
    pianoRoll.setBounds (overlay);
    // The mixer is a Blocks page: edge to edge under the header, so its way back
    // lines up with every other page's.
    mixerView.setBounds (getLocalBounds().withTop (headerBarBounds.getBottom()));
    sessionView.setBounds (overlay);

    // ── ARRANGER: the arrangement is the surface, not a footer ───────────────
    // Energy arc across the top, the editing toolbar under it, and the capture
    // timeline taking everything that remains. mixArrangeView (a read-only
    // snapshot of the same material) is no longer shown here — arrangementView
    // is the editable one, and two timelines stacked was the confusion.
    layoutArrangerSurface (overlay);

    // "One primary surface at a time" has to be ENFORCED, not just intended.
    // The overlays are opaque only where a component actually sits, so the gaps
    // between them — the arranger's toolbar row, for instance — were showing the
    // deck waveforms straight through from the perform screen underneath.
    if (pianoRollButton.getToggleState() || mixerButton.getToggleState()
        || sessionButton.getToggleState() || pianoRoll.isVisible() || libraryVisible)
        hidePerformSurface();

    layoutChannelBoard();
    layoutBlocksArrange();
    layoutExportPage();
}

// Hide every perform-screen control so an overlay surface reads as its own
// screen. resized() lays the perform surface out unconditionally and then calls
// this, which keeps the layout logic in one place at the cost of one extra pass.
void MainPluginEditor::hidePerformSurface()
{
    auto hide = [] (juce::Component& c) { c.setVisible (false); c.setBounds ({}); };

    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
    {
        auto& c = deckControls[(size_t) d];
        for (juce::Component* comp : { (juce::Component*) &c.play,     (juce::Component*) &c.cue,
                                       (juce::Component*) &c.volume,   (juce::Component*) &c.fader,
                                       (juce::Component*) &c.pitch,    (juce::Component*) &c.low,
                                       (juce::Component*) &c.mid,      (juce::Component*) &c.high,
                                       (juce::Component*) &c.filter,   (juce::Component*) &c.bpm,
                                       (juce::Component*) &c.beatOffset, (juce::Component*) &c.downbeat,
                                       (juce::Component*) &c.reverbMix, (juce::Component*) &c.echoMix,
                                       (juce::Component*) &c.macroKnob, (juce::Component*) &c.load,
                                       (juce::Component*) &c.loadStem,  (juce::Component*) &c.aiStems,
                                       (juce::Component*) &c.stemLane,  (juce::Component*) &c.keyInfo,
                                       (juce::Component*) &c.stemStatus, (juce::Component*) &c.extractMidi,
                                       (juce::Component*) &c.extractDrums, (juce::Component*) &c.keyLock,
                                       (juce::Component*) &c.liveKey,   (juce::Component*) &c.loopToggle,
                                       (juce::Component*) &c.loopIn,    (juce::Component*) &c.loopOut,
                                       (juce::Component*) &c.loopHalf,  (juce::Component*) &c.loopDouble,
                                       (juce::Component*) &c.slipButton, (juce::Component*) &c.quantizeButton,
                                       (juce::Component*) &c.introEndBtn,
                                       (juce::Component*) &c.outroStartBtn, (juce::Component*) &c.tempoInterpretation,
                                       (juce::Component*) &c.syncMode,  (juce::Component*) &c.keyTarget })
            hide (*comp);

        for (auto& b : c.hotCues)      hide (b);
        for (auto& b : c.toolTabs)     hide (b);
        for (auto& b : c.beatRollBtns) hide (b);
        for (auto& b : c.beatJumpBack) hide (b);
        for (auto& b : c.beatJumpFwd)  hide (b);
        for (auto& b : c.cfSideBtns)   hide (b);
        for (auto& b : c.compactStemButtons) hide (b);
        for (auto& s : c.stemGains)    hide (s);
        for (auto& s : c.stemFilt)     hide (s);
        for (auto& s : c.stemSend)     hide (s);
        for (auto& s : c.stemPitch)    hide (s);

        if (auto* w = deckWaves[(size_t) d].get())       hide (*w);
        if (auto* r = deckWaveRegions[(size_t) d].get()) hide (*r);
        if (auto* s = deckStrips[(size_t) d].get())      hide (*s);

        // Painted regions are keyed off these rectangles, so clearing them stops
        // paint() drawing deck panels, chips and stem cells behind the overlay.
        deckPanelBounds[(size_t) d]    = {};
        deckHeaderBounds[(size_t) d]   = {};
        // Collapsed decks are painted from a separate parent-owned rectangle.
        // Leaving it populated meant a secondary deck could reappear behind the
        // Replay toolbar even though every child control had been hidden.  This
        // was especially visible after focusing a loaded deck, when all of the
        // other loaded decks became collapsed monitors.
        deckCollapsedBounds[(size_t) d] = {};
        deckStemBounds[(size_t) d]     = {};
        deckStemFxBounds[(size_t) d]   = {};
        deckTabStripBounds[(size_t) d] = {};
        deckTabPanelBounds[(size_t) d] = {};
        deckMeterBounds[(size_t) d]    = {};
        layoutDeckHeaderChips (d);
    }

    for (auto& strip : channelStrips)
        if (auto* s = strip.get()) hide (*s);

    for (auto& p : pads) { hide (p.trigger); hide (p.load); hide (p.gain); }

    hideStageDock();
    hide (samplerLabel); hide (recordStatus);
    hide (performanceFlowButton);
    for (auto& button : sceneButtons) hide (button);
    performanceCoachBounds = {};

    addChannelTileBounds = {};
    emptySessionBounds = {};
    emptyAddSourceButton.setVisible (false);
    emptyAddSourceButton.setBounds ({});
}

// Controls that used to sit in a dock along the bottom of Perform. They still own
// their parameters and shortcuts; the Master and Tools pages are what people see.
void MainPluginEditor::hideStageDock()
{
    auto hide = [] (juce::Component& c) { c.setVisible (false); c.setBounds ({}); };
    for (int stem = 0; stem < 4; ++stem)
    {
        hide (masterStemGains[(size_t) stem]);
        hide (masterStemMutes[(size_t) stem]);
        hide (masterStemSolos[(size_t) stem]);
    }

    for (juce::Component* comp : { (juce::Component*) &mixerPanel,   (juce::Component*) &fxRack,
                                   (juce::Component*) &masterFxPad,  (juce::Component*) &syncBpmButton,
                                   (juce::Component*) &syncKeyButton, (juce::Component*) &master,
                                   (juce::Component*) &masterFilter,
                                   (juce::Component*) &limiter,      (juce::Component*) &aiMasterButton,
                                   (juce::Component*) &resetOutputButton,
                                   (juce::Component*) &monitorMonoButton,
                                   (juce::Component*) &monitorDimButton,
                                   (juce::Component*) &monitorMuteButton,
                                   (juce::Component*) &resetMetersButton,
                                   (juce::Component*) &aiMasterMode, (juce::Component*) &aiMasterAmount,
                                   (juce::Component*) &crossfader, (juce::Component*) &transitionFrom,
                                   (juce::Component*) &transitionTo, (juce::Component*) &crossfaderCurve,
                                   (juce::Component*) &crossfaderCenter, (juce::Component*) &crossfaderReverse,
                                   (juce::Component*) &masterTapButton, (juce::Component*) &masterKeyLockButton,
                                   (juce::Component*) &micGain, (juce::Component*) &micMonitor,
                                   (juce::Component*) &liveMidiButton, (juce::Component*) &camelotButton,
                                   (juce::Component*) &midiLearnButton, (juce::Component*) &stemLinkToggle,
                                   (juce::Component*) &revealRecordingButton, (juce::Component*) &reloadIntoDecksButton })
        hide (*comp);
}

// Lays out the ARRANGER surface inside `bounds`, and hides every one of its
// controls when the ARRANGER view is not the active one. Split out of resized()
// because it owns a self-contained set of ~14 components whose visibility is
// driven by the nav toggle rather than by the perform layout.
void MainPluginEditor::layoutArrangerSurface (juce::Rectangle<int> bounds)
{
    namespace T = stemdeck::tokens;

    juce::Component* arrangerControls[] = {
        &arrangementLabel, &previousTakeButton, &nextTakeButton,
        &launchAllButton, &playArrButton, &arrRecordButton, &arrAddTrackButton,
        &keepLastButton, &arrLoopButton,
        &arrZoomOutButton, &arrZoomInButton, &arrZoomFitButton,
        &snapToggleButton, &arrGrid, &razorButton, &arrAutomationButton, &arrFollowButton, &overlapModeButton,
        &undoButton, &redoButton, &bounceEditsButton };

    const bool showing = pianoRollButton.getToggleState() && ! wantsBlocksArrange();
    arrangeBlocksButton.setVisible (showing && ! bounds.isEmpty());
    if (! showing || bounds.isEmpty())
    {
        for (auto* c : arrangerControls) { c->setVisible (false); c->setBounds ({}); }
        arrangementView.setVisible (false);
        arrangementView.setBounds ({});
        return;
    }

    for (auto* c : arrangerControls) c->setVisible (true);
    arrangementView.setVisible (true);
    // The Pulsebox-inspired editor rail owns selection, razor, automation,
    // duplicate and lock whenever the timeline is wide enough. Compact layouts
    // retain the original top-row controls instead of losing those actions.
    const bool useIntegratedToolRail = bounds.getWidth() >= 760;
    razorButton.setToggleState (arrangementView.isRazorMode(), juce::dontSendNotification);
    arrAutomationButton.setToggleState (arrangementView.hasVisibleAutomation(),
                                        juce::dontSendNotification);
    const int shownTake = selectedPerformanceTake >= 0
                            ? selectedPerformanceTake + 1
                            : juce::jmax (1, processorRef.getCurrentTakeNumber());
    arrangementLabel.setText ("Take " + juce::String (shownTake),
                              juce::dontSendNotification);
    previousTakeButton.setEnabled (selectedPerformanceTake > 0);
    nextTakeButton.setEnabled (selectedPerformanceTake >= 0
                               && selectedPerformanceTake + 1
                                      < (int) performanceTakeHistory.size());
    arrAddTrackButton.setEnabled (
        arrangementView.getVisibleLanes() < ArrangementRecorderView::numLanes);

    // The first Replay view is intentionally an editor, not a DAW cockpit.
    // Grid resolution, overlap policy, automation and launch mode return with
    // Tools, while the everyday play/split/undo workflow remains obvious.
    if (! advancedVisible)
        for (auto* c : { (juce::Component*) &launchAllButton,
                         (juce::Component*) &arrFollowButton,
                         (juce::Component*) &arrZoomOutButton,
                         (juce::Component*) &arrZoomInButton,
                         (juce::Component*) &arrGrid,
                         (juce::Component*) &arrAutomationButton,
                         (juce::Component*) &overlapModeButton })
        {
            c->setVisible (false);
            c->setBounds ({});
        }

    // Ableton-like hierarchy: transport and follow/zoom stay stable on row one;
    // grid, tools and edit history live on a separate row beneath it.
    auto transportRow = bounds.removeFromTop (34);
    arrangementLabel.setBounds (transportRow.removeFromLeft (juce::jmin (238, transportRow.getWidth() / 4))
                                             .reduced (2, 1));
    previousTakeButton.setBounds (transportRow.removeFromLeft (54).reduced (1, 4));
    nextTakeButton.setBounds (transportRow.removeFromLeft (54).reduced (1, 4));
    transportRow.removeFromLeft (T::gap4);

    auto viewTools = transportRow.removeFromRight (advancedVisible ? 220 : 54);
    if (advancedVisible)
    {
        arrFollowButton.setBounds (viewTools.removeFromLeft (68).reduced (1, 4));
        viewTools.removeFromLeft (T::gap3);
        arrZoomOutButton.setBounds (viewTools.removeFromLeft (34).reduced (1, 4));
        arrZoomInButton .setBounds (viewTools.removeFromLeft (34).reduced (1, 4));
    }
    arrZoomFitButton.setBounds (viewTools.removeFromLeft (44).reduced (1, 4));

    auto cluster = transportRow.withSizeKeepingCentre (
        juce::jmin (transportRow.getWidth(), 68 * (advancedVisible ? 5 : 4)
                                             + T::gap4 * (advancedVisible ? 4 : 3)), 28);
    auto transport = [&cluster] (juce::Component& c, int w)
    {
        c.setBounds (cluster.removeFromLeft (w));
        cluster.removeFromLeft (T::gap4);
    };
    if (advancedVisible) transport (launchAllButton, 68);
    transport (playArrButton, 68);
    transport (arrRecordButton, 68);
    transport (keepLastButton, 68);
    transport (arrLoopButton, 68);

    auto editRow = bounds.removeFromTop (32).reduced (0, 2);
    auto chip = [&editRow] (juce::Component& c, int w)
    {
        c.setBounds (editRow.removeFromLeft (w));
        editRow.removeFromLeft (T::gap3);
    };
    chip (arrangeBlocksButton, 72);
    chip (arrAddTrackButton, 82);
    chip (snapToggleButton, 54);
    if (advancedVisible) chip (arrGrid, 74);
    if (! useIntegratedToolRail)
        chip (razorButton, 58);
    else
    {
        razorButton.setVisible (false);
        razorButton.setBounds ({});
    }
    if (advancedVisible)
    {
        if (! useIntegratedToolRail)
            chip (arrAutomationButton, 92);
        else
        {
            arrAutomationButton.setVisible (false);
            arrAutomationButton.setBounds ({});
        }
        chip (overlapModeButton, 64);
    }
    editRow.removeFromLeft (T::gap5);
    chip (undoButton, 52);
    chip (redoButton, 52);
    chip (bounceEditsButton, 88);

    bounds.removeFromTop (T::gap3);
    arrangementView.setBounds (bounds);   // the timeline takes everything left
}

void MainPluginEditor::refreshMixArrangement()
{
    using namespace stemdeck::session;
    const double bpm = juce::jmax (60.0, processorRef.getTransportSnapshot().bpm);

    auto paramVal = [this] (const juce::String& id) -> double
    { if (auto* p = processorRef.parameters().getRawParameterValue (id)) return p->load(); return 0.0; };

    // Building a SessionModel allocates tracks/events and invalidates the view.
    // Most timer ticks only move a playhead, so describe the structural/mix state
    // and rebuild solely when that signature changes.
    juce::String signature;
    signature.preallocateBytes (512);
    signature << juce::String (bpm, 4) << '|'
              << juce::String (processorRef.getRecordingSampleRate(), 1) << '|'
              << juce::String (paramVal ("crossfader"), 4);
    int firstLoadedDeck = -1;
    double firstDeckStart = 0.0;
    int loadedCount = 0;
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
    {
        const auto path = processorRef.getDeckPath (d);
        if (path.isEmpty()) continue;
        if (firstLoadedDeck < 0)
        {
            firstLoadedDeck = d;
            firstDeckStart = loadedCount * 32.0;
        }
        const auto prefix = deckPrefix (d);
        signature << '|' << d << ':' << path
                  << ':' << juce::String (paramVal (prefix + "Fader"), 4)
                  << ':' << processorRef.getDeckCfSide (d)
                  << ':' << juce::String (paramVal (prefix + "Low"), 4)
                  << ':' << (paramVal (prefix + "Play") > 0.5 ? 1 : 0);
        if (auto a = processorRef.getDeckLoadedAudio (d))
            signature << ':' << processorRef.getDeckAnalysisStamp (d)
                      << ':' << a->numSourceSamples();
        ++loadedCount;
    }
    for (const auto& point : masterTempoLaneNorm)
        signature << "|t:" << juce::String (point.first, 5)
                  << ':' << juce::String (point.second, 4);

    if (signature == mixArrangementStateKey)
    {
        if (firstLoadedDeck >= 0)
            mixArrangeView.setPlayheadBeat (
                firstDeckStart + processorRef.getDeckPlayheadSeconds (firstLoadedDeck) * bpm / 60.0);
        return;
    }
    mixArrangementStateKey = signature;

    SessionModel s;
    s.masterTempo = bpm;
    s.sampleRate = juce::jmax (8000.0, processorRef.getRecordingSampleRate());

    int placed = 0;
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
    {
        if (processorRef.getDeckPath (d).isEmpty()) continue;
        const double at = placed * 32.0;                       // stagger clips by 8 bars

        TrackRef t; t.id = juce::String (d); t.path = processorRef.getDeckPath (d);
        if (auto a = processorRef.getDeckLoadedAudio (d))
        {
            t.durationSec = a->numSourceSamples() / juce::jmax (1.0, a->sourceSampleRate);
            const auto found = processorRef.getDeckAnalysis (d);
            t.bpm = found.detectedBpm; t.keyPitchClass = found.keyPitchClass; t.keyIsMinor = found.keyIsMinor;
        }
        s.addTrack (t);

        Event load; load.type = EventType::deckLoad; load.deck = d; load.atBeat = at; load.trackId = t.id; s.addEvent (load);
        Event fad;  fad.type = EventType::param; fad.deck = d; fad.atBeat = at; fad.paramId = "fader";
        fad.value = juce::jlimit (0.0, 1.0, paramVal (deckPrefix (d) + "Fader")); s.addEvent (fad);
        Event cs;   cs.type = EventType::param; cs.deck = d; cs.atBeat = at; cs.paramId = "cfSide";
        cs.value = processorRef.getDeckCfSide (d); s.addEvent (cs);
        Event lo;   lo.type = EventType::param; lo.deck = d; lo.atBeat = at; lo.paramId = "low";
        lo.value = paramVal (deckPrefix (d) + "Low"); s.addEvent (lo);
        if (paramVal (deckPrefix (d) + "Play") > 0.5)
        { Event pl; pl.type = EventType::transport; pl.deck = d; pl.transport = TransportKind::play; pl.atBeat = at; s.addEvent (pl); }
        ++placed;
    }

    Event cf; cf.type = EventType::param; cf.deck = 0; cf.atBeat = 0.0; cf.paramId = "crossfader";
    cf.value = juce::jlimit (0.0, 1.0, paramVal ("crossfader")); s.addEvent (cf);

    // Fold the retroactive tempo lane into the session (normalised beat -> beats), so
    // it re-times this arrangement and anything exported from it (§5.4).
    if (! masterTempoLaneNorm.empty())
    {
        double lastBeat = 0.0;
        for (const auto& e : s.events) lastBeat = juce::jmax (lastBeat, e.atBeat);
        const double totalBeats = juce::jmax (16.0, lastBeat);
        for (const auto& p : masterTempoLaneNorm)
            s.setTempoPoint ((double) p.first * totalBeats, p.second);
    }

    mixArrangeView.setSession (s);
    // Playhead from the first loaded deck's position.
    if (firstLoadedDeck >= 0)
        mixArrangeView.setPlayheadBeat (
            firstDeckStart + processorRef.getDeckPlayheadSeconds (firstLoadedDeck) * bpm / 60.0);
}
