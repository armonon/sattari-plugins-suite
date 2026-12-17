// MainPluginEditor — paint(): the perform surface and shell.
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

void MainPluginEditor::paint (juce::Graphics& g)
{
    lookAndFeel.paintModernBackground (g, getLocalBounds());
    // Parent-painted deck cards are not JUCE child components, so setVisible(false)
    // cannot protect Replay from a stale rectangle published by an interrupted
    // resize. Navigation state is the final authority over whether they may paint.
    const bool paintPerformSurface = ! pianoRollButton.getToggleState()
                                  && ! mixerButton.getToggleState()
                                  && ! sessionButton.getToggleState()
                                  && ! pianoRoll.isVisible()
                                  && ! libraryVisible && ! browserVisible;

    // Three stable destinations. The detailed mixer is deliberately contextual:
    // users travel Set -> Perform -> Replay instead of guessing which of four
    // technical workspaces contains the next step.
    {
        static const char* navLabels[4] = { "Library", "Perform", "Arrange", "Session" };
        const juce::Button* navBtns[4] = { &toggleLibraryButton, &navDecksButton,
                                           &pianoRollButton, &sessionButton };
        for (int i = 0; i < 4; ++i)
        {
            const auto cell = navRects[(size_t) i];
            if (cell.isEmpty()) continue;
            const bool active = navBtns[i]->getToggleState() || (i == 0 && browserVisible);
            // Blocks tabs: the surface you are on is a solid ink tab, the rest are words.
            const auto tab = cell.toFloat().reduced (0.0f, 2.0f);
            if (active)
            {
                g.setColour (stemdeck::tokens::c (stemdeck::tokens::selected));
                g.fillRoundedRectangle (tab, stemdeck::tokens::radiusControl);
            }
            g.setColour (stemdeck::tokens::c (active ? stemdeck::tokens::bgApp : stemdeck::tokens::fgPrimary));
            g.setFont (stemdeck::tokens::ui (14.0f, true));
            g.drawFittedText ((i == 0 && browserVisible) ? "Explore" : navLabels[i], cell, juce::Justification::centred, 1);
        }
    }

    if (! projectToolbarBounds.isEmpty())
    {
        namespace T = stemdeck::tokens;
        const auto bar = projectToolbarBounds.toFloat();
        g.setColour (T::c (T::bgPanel));
        g.fillRoundedRectangle (bar, T::radiusWell);
        g.setColour (T::c (T::selected).withAlpha (0.85f));
        g.fillRoundedRectangle (bar.getX(), bar.getY() + 7.0f, 3.0f,
                                bar.getHeight() - 14.0f, 1.5f);

        if (! projectToolbarLabelBounds.isEmpty())
        {
            auto label = projectToolbarLabelBounds;
            g.setColour (T::c (T::fgPrimary));
            g.setFont (T::section (12.0f));
            g.drawText ("PROJECT", label.removeFromTop (17), juce::Justification::centredLeft);
            g.setColour (T::c (T::fgMuted));
            g.setFont (T::technical (7.5f));
            g.drawText ("LIVE CLOCK", label, juce::Justification::centredLeft);
        }

        g.setColour (T::c (T::fgMuted));
        g.setFont (T::technical (7.0f, true).withExtraKerningFactor (0.03f));
        if (! projectTempoLabelBounds.isEmpty())
            g.drawText ("TEMPO / BPM", projectTempoLabelBounds, juce::Justification::centredLeft);
        if (! projectKeyLabelBounds.isEmpty())
            g.drawText ("PROJECT KEY", projectKeyLabelBounds, juce::Justification::centredLeft);

        if (projectToolbarStatusBounds.getWidth() >= 140)
        {
            int armed = 0;
            const int trackDecks = processorRef.getNumTrackDecks();
            for (int d = 0; d < trackDecks; ++d)
                if (auto* value = processorRef.parameters().getRawParameterValue (deckPrefix (d) + "Sync"))
                    armed += value->load() > 0.5f ? 1 : 0;
            const bool inHost = processorRef.wrapperType != juce::AudioProcessor::wrapperType_Standalone
                             && processorRef.wrapperType != juce::AudioProcessor::wrapperType_Undefined;
            const auto* cueBus = processorRef.getBus (false, 1);
            const bool cueReady = cueBus != nullptr && cueBus->isEnabled();
            const auto status = juce::String (armed) + "/"
                              + juce::String (trackDecks) + " SYNC  /  CUE "
                              + (cueReady ? "ON" : "OFF") + "  /  "
                              + (inHost ? "HOST" : "INTERNAL") + "  /  4/4";
            g.setColour (T::c (armed > 0 ? T::signal : T::fgMuted).withAlpha (0.78f));
            g.setFont (T::technical (8.0f, true));
            g.drawFittedText (status, projectToolbarStatusBounds,
                              juce::Justification::centredRight, 1);
        }
    }

    // Perform prompt: one short next action. Audio/CPU/buffer health already lives
    // directly above, sync state lives in the project bar, and capture has a large
    // red control. Repeating all three as pills made this row read like another
    // dashboard instead of a calm performance hint.
    if (paintPerformSurface && ! performanceCoachBounds.isEmpty())
    {
        // Flat: no divider rule under the prompt row.

        int loaded = 0, playing = 0;
        for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
        {
            if (deckHasContent (d)) ++loaded;
            if (auto* p = processorRef.parameters().getRawParameterValue (deckPrefix (d) + "Play");
                p != nullptr && p->load() > 0.5f) ++playing;
        }
        const bool recording = processorRef.isMasterRecording();
        juce::String objective;
        if (recording)       objective = "Recording your performance";
        else if (loaded == 0) objective = "Drop a track to begin";
        else if (playing == 0) objective = "Ready to play";
        else if (loaded == 1) objective = "Playing / Add another source to mix";
        else                  objective = "Playing";

        auto row = performanceCoachBounds.reduced (14, 0);
        row.removeFromLeft (122);    // the "All channels" button
        row.removeFromRight (250);   // Flow + live scene buttons occupy this cluster
        g.setColour (stemdeck::tokens::c (recording ? stemdeck::tokens::meterHot : stemdeck::tokens::fgTertiary));
        g.setFont (stemdeck::tokens::ui (12.0f));
        g.drawFittedText (objective, row, juce::Justification::centredLeft, 1);
    }

    // --- Pad-trigger flash: colour halo that decays over ~350 ms ---
    {
        const double nowMs = juce::Time::getMillisecondCounterHiRes();
        for (int i = 0; i < PadBank::numPads; ++i)
        {
            const double age = nowMs - padFlashMs[(size_t) i];
            if (age < 0.0 || age > 350.0) continue;
            const float k = 1.0f - (float) (age / 350.0);
            const auto pb = pads[(size_t) i].trigger.getBounds().toFloat();
            if (pb.isEmpty()) continue;
            g.setColour (juce::Colour (padSpectrum (i)).withAlpha (0.30f * k * k));
            g.fillRoundedRectangle (pb, stemdeck::tokens::radiusControl);
        }
    }

    // --- Tempo chip in the right cluster ---
    if (! tempoChipBounds.isEmpty())
    {
        namespace sdp = stemdeck::tokens;
        const auto r = tempoChipBounds.toFloat();
        g.setColour (juce::Colour (sdp::bgWell));
        g.fillRoundedRectangle (r, sdp::radiusControl);
        // The slider and key selector draw their own honest labels. A second
        // painted TEMPO caption here collided with GLOBAL TEMPO at compact sizes.
    }

    if (! browserPanelBounds.isEmpty())
    {
        namespace T = stemdeck::tokens;
        const auto panel = browserPanelBounds.toFloat();
        g.setColour (T::c (T::bgPanel));
        g.fillRoundedRectangle (panel, T::radiusPanel);

        auto header = browserTitleBounds;
        auto rail = header.removeFromLeft (3).reduced (0, 4);
        g.setColour (T::c (T::deckA));
        g.fillRoundedRectangle (rail.toFloat(), 1.5f);
        header.removeFromLeft (13);
        g.setColour (T::c (T::fgPrimary));
        g.setFont (T::section (19.0f));
        g.drawText ("EXPLORE", header.removeFromTop (29), juce::Justification::centredLeft);
        g.setColour (T::c (T::fgTertiary));
        g.setFont (T::technical (9.5f));
        g.drawText (u8 ("Browse audio and plugins \xc2\xb7 drag them exactly where they should play"),
                    header, juce::Justification::centredLeft);
    }

    // --- "+" add-channel tile: the channel model, visible in the layout ---
    if (! addChannelTileBounds.isEmpty())
    {
        namespace sdp = stemdeck::tokens;
        auto r = addChannelTileBounds.toFloat().reduced (2.0f);

        // Flat empty slot: a faint tint of the panel tone (no dashed frame).
        // The "+" and its caption carry the affordance.
        g.setColour (juce::Colour (sdp::bgPanel).withAlpha (0.55f));
        g.fillRoundedRectangle (r, sdp::radiusPanel);

        const auto c = r.getCentre();
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::selected).withAlpha (0.85f));
        const float armLen = 9.0f, thick = 2.0f;
        g.fillRoundedRectangle (c.x - armLen, c.y - thick * 0.5f, armLen * 2.0f, thick, 1.0f);
        g.fillRoundedRectangle (c.x - thick * 0.5f, c.y - armLen, thick, armLen * 2.0f, 1.0f);

        g.setColour (juce::Colour (sdp::fgTertiary));
        g.setFont (stemdeck::tokens::technical (8.0f, true).withExtraKerningFactor (0.06f));
        g.drawText ("SOURCE", addChannelTileBounds.withTop (addChannelTileBounds.getCentreY() + 16).withHeight (12),
                    juce::Justification::centred);
    }

    // A new set begins as an invitation, not four implementation slots. The
    // button is a child component so it remains fully accessible; this parent
    // layer supplies the calm musical context around it.
    if (paintPerformSurface && ! emptySessionBounds.isEmpty())
    {
        namespace T = stemdeck::tokens;
        const auto centre = emptySessionBounds.withSizeKeepingCentre (
            juce::jmin (480, emptySessionBounds.getWidth()),
            juce::jmin (300, emptySessionBounds.getHeight()));
        const auto halo = centre.toFloat().reduced (22.0f, 8.0f);
        g.setGradientFill (juce::ColourGradient (
            T::c (T::selected).withAlpha (0.055f), halo.getCentre(),
            T::c (T::bgApp).withAlpha (0.0f), { halo.getRight(), halo.getBottom() }, true));
        g.fillEllipse (halo);

        auto copy = centre.withTrimmedTop (centre.getHeight() / 2 + 28);
        g.setColour (T::c (T::fgPrimary));
        g.setFont (T::ui (20.0f, true));
        g.drawText ("Add Source", copy.removeFromTop (30), juce::Justification::centred);
        g.setColour (T::c (T::fgTertiary));
        g.setFont (T::ui (12.5f));
        g.drawText ("Drop music here, or add something you can play",
                    copy.removeFromTop (24), juce::Justification::centred);
        g.setColour (T::c (T::fgMuted));
        g.setFont (T::technical (9.0f));
        g.drawFittedText ("TRACK   /   INSTRUMENT   /   MIC   /   MIDI",
                          copy.removeFromTop (22), juce::Justification::centred, 1);
    }

    // --- Deck panels: flat brand-palette card per deck, accent stripe at the top ---
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        if (! paintPerformSurface) continue;
        auto deckBounds = deckPanelBounds[(size_t) i];
        if (deckBounds.isEmpty())
            continue;
        const bool deckPlaying = processorRef.parameters().getRawParameterValue (deckPrefix (i) + "Play")->load() > 0.5f;
        const auto stateAccent = processorRef.isMasterRecording()
                               ? juce::Colour (stemdeck::tokens::meterHot)
                               : deckPlaying ? juce::Colour (stemdeck::tokens::stemBas)
                                             : deckAccent (i);
        // Reference §3: radius-panel (9), and identity carried by a 3px LEFT rail
        // rather than a top stripe — the same rail an idle channel uses (§4), so a
        // deck and a channel read as the same kind of object.
        drawPanel (g, deckBounds, stateAccent, stemdeck::tokens::radiusPanel,
                   deckPlaying || processorRef.isMasterRecording());
        {
            juce::Graphics::ScopedSaveState railClip (g);
            juce::Path rounded;
            rounded.addRoundedRectangle (deckBounds.toFloat(), stemdeck::tokens::radiusPanel);
            g.reduceClipRegion (rounded);
            g.setColour (deckAccent (i).withAlpha (deckPlaying ? 0.95f : 0.75f));
            g.fillRect (deckBounds.removeFromLeft (3));
        }

        // Segmented-control track + the well its active panel sits in.
        if (const auto strip = deckTabStripBounds[(size_t) i]; ! strip.isEmpty())
        {
            g.setColour (stemdeck::tokens::c (stemdeck::tokens::bgWell2));
            g.fillRoundedRectangle (strip.toFloat(), stemdeck::tokens::radiusControl);
        }
        if (const auto well = deckTabPanelBounds[(size_t) i]; ! well.isEmpty())
        {
            g.setColour (stemdeck::tokens::c (stemdeck::tokens::bgWell));
            g.fillRoundedRectangle (well.toFloat(), stemdeck::tokens::radiusWell);
        }

        // --- Deck header strip: letter badge + filename + key chip ---
        // The badge / BPM / key rectangles are HIT TARGETS and are computed by
        // layoutDeckHeaderChips() during resized(); paint() only reads them.
        if (! deckHeaderBounds[(size_t) i].isEmpty())
        {
            namespace T = stemdeck::tokens;

            // ── Row 1: identity ──────────────────────────────────────────────
            const juce::String letter = juce::String::charToString ((juce_wchar) ('A' + i));
            const auto badge = deckBadgeBounds[(size_t) i];
            g.setColour (deckAccent (i).withAlpha (0.95f));
            g.fillRoundedRectangle (badge.toFloat(), 4.0f);
            g.setColour (stemdeck::tokens::c (stemdeck::tokens::barText));
            g.setFont (juce::FontOptions (11.0f, juce::Font::bold));
            g.drawText (letter, badge, juce::Justification::centred);
            // Master-deck indicator: bright white ring around the letter badge
            // (this deck is the BPM/Key sync reference). Click any badge to change.
            if (i == masterDeckIndex)
            {
                // Flat: a small ink dot on the badge's corner, not a ring.
                g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgPrimary));
                g.fillEllipse ((float) badge.getRight() - 4.0f, (float) badge.getY() - 1.0f, 5.0f, 5.0f);
            }

            // The track name is HERO tier: it is the strip's identity and now owns
            // the full column width on its own row, at tName rather than sharing a
            // 22px row with three chips (which left it about six characters).
            const auto nameBox = deckNameBounds[(size_t) i];
            if (! nameBox.isEmpty())
            {
                if (! deckHasContent (i))
                {
                    g.setColour (juce::Colour (T::fgMuted).withAlpha (0.8f));
                    g.setFont (juce::FontOptions (T::tSmall, juce::Font::bold).withKerningFactor (T::trackLabel));
                    g.drawText ("EMPTY", nameBox, juce::Justification::centredLeft);
                }
                else
                {
                    static const char* kDemoTitle[4] = {
                        "Moneyplagg & MealThePred\xe2\x80\xa6",
                        "Life is real controlle way",
                        "Moneyplagg & MealThePred\xe2\x80\xa6",
                        "" };
                    const auto path = processorRef.getDeckPath (i);
                    const auto file = juce::File (path).getFileNameWithoutExtension();
                    const bool useDemo = showcaseMode && i < 4 && kDemoTitle[i][0] != '\0';
                    const auto display = useDemo ? juce::String (juce::CharPointer_UTF8 (kDemoTitle[i]))
                                                 : (file.isNotEmpty() ? file : juce::String ("Untitled"));
                    g.setColour (juce::Colour (T::fgPrimary).withAlpha (0.95f));
                    g.setFont (juce::FontOptions (T::tName, juce::Font::bold));
                    g.drawText (display, nameBox, juce::Justification::centredLeft, true);
                }
            }

            // ── Row 2: the numerics ──────────────────────────────────────────
            if (deckHasContent (i))
            {
                const auto bpmValue   = deckControls[(size_t) i].bpm.getValue();
                const auto detectKey  = deckControls[(size_t) i].keyInfo.getText().upToFirstOccurrenceOf (" ", false, false);
                const int  keyChoice  = (int) std::round (processorRef.parameters().getRawParameterValue (deckPrefix (i) + "KeyTarget")->load());
                const bool detectValid = detectKey.isNotEmpty() && detectKey != "Key:" && detectKey != "unknown";
                const auto keyText     = keyChoice > 0 ? processorRef.getKeyTargetChoices()[keyChoice]
                                                       : (detectValid ? detectKey : juce::String (juce::CharPointer_UTF8 ("\xe2\x80\x94")));

                // Interactive chips read brighter than static ones — that IS the
                // affordance (drag the BPM, click the key).
                auto drawChip = [&] (juce::Rectangle<int> chip, const juce::String& text,
                                     float size, juce::Colour col)
                {
                    // Flat readout: a quiet tint of its colour, no outline.
                    g.setColour (col.withAlpha (0.14f));
                    g.fillRoundedRectangle (chip.toFloat(), T::radiusPill);
                    g.setColour (col);
                    g.setFont (juce::FontOptions (size, juce::Font::bold));
                    g.drawText (text, chip.reduced (5, 0), juce::Justification::centred);
                };

                if (const auto bpmChip = deckBpmChipBounds[(size_t) i]; ! bpmChip.isEmpty())
                {
                    // The two tempo engines disagreed about this track. Mark the
                    // readout like an untrusted key ("?", amber) while it still
                    // shows the detected tempo; once the user sets their own BPM
                    // the readout is theirs and carries no flag. Double-click
                    // opens the tempo panel, which names the other engine's answer.
                    // The chip shows the tempo the grid actually uses: a x1.5
                    // correction of a 116.7 detection reads 175.0, not 116.7.
                    const auto ana = processorRef.getDeckActiveAnalysis (i);
                    const bool corrected = deckTempoInterpretation (i) != 0;
                    const bool disputed = ! corrected && ana.tempoDisputed()
                                       && std::abs ((double) bpmValue - (double) ana.detectedBpm) < 0.05;
                    const double shown = (double) bpmValue * deckTempoFactor (i);
                    drawChip (bpmChip, juce::String (shown, 1) + (disputed ? "?" : ""), T::tControl,
                              disputed ? juce::Colour (T::warn2) : deckAccent (i));
                }

                if (const auto keyChip = deckKeyChipBounds[(size_t) i]; ! keyChip.isEmpty())
                {
                    // The key the track PLAYS IN, in Camelot. While a match
                    // transposes it: "8A > 9A". Colour is the harmonic verdict
                    // against the project key — signal = compatible, warn =
                    // clash — so "is this in key" is a glance, not arithmetic.
                    // §A3: a detection below the trust floor is marked "?".
                    using namespace stemdeck::keymatch;
                    const auto ana      = processorRef.getDeckActiveAnalysis (i);
                    const auto trackKey = processorRef.getDeckTrackKey (i);
                    const int  shift    = processorRef.getDeckKeyMatchShift (i);
                    const auto landed   = transposed (trackKey, shift);
                    const auto project  = processorRef.getProjectKey();
                    const bool untrusted = keyChoice == 0 && ana.keyLowConfidence;
                    juce::String text;
                    if (! trackKey.valid())
                        text = keyText;   // legacy readout / em dash
                    else if (shift != 0)
                        text = camelotLabel (trackKey) + juce::String (juce::CharPointer_UTF8 (" \xe2\x86\x92 ")) + camelotLabel (landed);
                    else
                        text = camelotLabel (trackKey);
                    auto keyCol = deckAccent (i);
                    if (untrusted)                                    keyCol = juce::Colour (T::warn2);
                    else if (trackKey.valid() && project.valid())     keyCol = compatible (landed, project) ? juce::Colour (T::signal)
                                                                                                            : juce::Colour (T::warn2);
                    drawChip (keyChip, text + (untrusted ? "?" : ""), T::tBody, keyCol);
                }

                if (const auto matchChip = deckMatchChipBounds[(size_t) i]; ! matchChip.isEmpty())
                {
                    const auto mode = processorRef.getDeckKeyMatchMode (i);
                    const bool on = mode != stemdeck::keymatch::Mode::off;
                    const auto col = on ? juce::Colour (T::signal) : juce::Colour (T::fgSecondary);
                    T::flatChip (g, matchChip.toFloat(), col, on);
                    g.setColour (on ? col : col.withAlpha (0.7f));
                    g.setFont (juce::FontOptions (T::tBody, juce::Font::bold));
                    g.drawText (mode == stemdeck::keymatch::Mode::sameKey ? "KEY=" : "MATCH",
                                matchChip, juce::Justification::centred);
                }

                // Keep sync in the same painted chip layer as BPM and key. The
                // previous moving child button could leave stale copies behind
                // while the focused deck animated between widths.
                if (const auto syncChip = deckSyncChipBounds[(size_t) i]; ! syncChip.isEmpty())
                {
                    const bool syncOn = processorRef.parameters().getRawParameterValue (
                        deckPrefix (i) + "Sync")->load() > 0.5f;
                    const auto syncCol = syncOn ? juce::Colour (T::signal)
                                                : juce::Colour (T::fgSecondary);
                    T::flatChip (g, syncChip.toFloat(), syncCol, syncOn);
                    g.setColour (syncOn ? syncCol : syncCol.withAlpha (0.7f));
                    g.setFont (juce::FontOptions (T::tBody, juce::Font::bold));
                    g.drawText ("SYNC", syncChip, juce::Justification::centred);
                }

                // ANALYSIS provenance — which engine produced the grid and key.
                //
                // This chip used to read `deckHasNeuralStems()`, which returns true
                // when ANY stem buffer is loaded, from any source. So it printed
                // NEURAL for stems produced by the demucs CLI, and printed it in
                // builds where ONNX was compiled out entirely — asserting something
                // the app could not know. §A3 asks the readout to say which engine
                // won; TrackAnalysis::Source records exactly that, per field, so
                // read it instead of inferring from the presence of audio.
                if (const auto srcChip = deckSrcChipBounds[(size_t) i]; ! srcChip.isEmpty())
                {
                    const auto ana = processorRef.getDeckActiveAnalysis (i);
                    const bool neuralBeat = ana.beatSource == TrackAnalysis::Source::neural;
                    const bool neuralKey  = ana.keySource  == TrackAnalysis::Source::neural;
                    const bool anyNeural  = neuralBeat || neuralKey;

                    // Name the dimension when only one engine won, rather than
                    // flattening "neural got the grid, DSP kept the key" to NEURAL.
                    const char* labelText = anyNeural
                        ? (neuralBeat && neuralKey ? "NEURAL"
                                                   : (neuralBeat ? "N:GRID" : "N:KEY"))
                        : "DSP";

                    const auto srcCol = anyNeural ? stemdeck::tokens::c (stemdeck::tokens::neural)
                                                  : juce::Colour (T::fgTertiary);
                    g.setColour (srcCol.withAlpha (0.10f));
                    g.fillRoundedRectangle (srcChip.toFloat(), T::radiusPill);
                    g.setColour (srcCol.withAlpha (0.65f));
                    g.setFont (juce::FontOptions (T::tCaption, juce::Font::bold).withKerningFactor (T::trackLabel));
                    g.drawText (labelText, srcChip, juce::Justification::centred);
                }
            }
        }

        // --- STEM SEPARATION centerpiece: accent-tinted module + per-stem labels ---
        auto stemBox = deckStemBounds[(size_t) i];
        if (! stemBox.isEmpty())
        {
            // djay-Pro stem cells: DRUMS | BASS | MUSIC | VOCALS | FX — each a
            // rounded box with a header; matches the fader layout in resized().
            static constexpr std::array<const char*, 5> cellNames { "DRUMS", "BASS", "MUSIC", "VOCALS", "FX" };
            const int cellW = juce::jmax (28, stemBox.getWidth() / 5);
            auto cells = stemBox;
            for (int s = 0; s < 5; ++s)
            {
                const auto cell = (s < 4 ? cells.removeFromLeft (cellW) : cells).reduced (3, 2);
                g.setColour (deckAccent (i).withAlpha (0.08f));
                g.fillRoundedRectangle (cell.toFloat(), stemdeck::tokens::radiusControl);

                g.setColour (deckAccent (i).withAlpha (0.92f));
                g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
                g.drawText (cellNames[(size_t) s], cell.withHeight (12).translated (0, 2),
                            juce::Justification::centred);

                if (s == 4)   // FX cell caption under the reverb knob (C = Delay, per mockup)
                {
                    g.setColour (juce::Colour (stemdeck::tokens::fgTertiary));
                    g.setFont (juce::FontOptions (8.5f));
                    g.drawText (i == 2 ? "Delay" : "Reverb", cell.withTop (cell.getBottom() - 11).translated (0, -1),
                                juce::Justification::centred);
                }
            }

            // (NEURAL / DSP separation-source badge now lives in the deck header —
            // see 1.1 — so it no longer collides with the VOCALS cell label.)
        }
    }

    // --- Control labels above each control (matches djay-Pro nomenclature) ---
    g.setFont (stemdeck::tokens::ui (stemdeck::tokens::tSmall, true));
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        if (! paintPerformSurface) continue;
        const auto& controls = deckControls[(size_t) i];
        auto drawAbove = [&g] (const juce::String& text, const juce::Component& component)
        {
            // A component can remain logically visible while a compact workspace
            // gives it an empty layout rectangle.  Drawing relative to that empty
            // rectangle leaked a clipped label into the editor's top-left corner.
            if (! component.isVisible() || component.getBounds().isEmpty()) return;
            // Expanded horizontally because the label belongs to the CELL, not to the
            // knob inside it. An EQ knob is ~16px wide at a four-channel layout, so
            // measuring the label against the knob ellipsized "HIGH" to "HI…" —
            // which breaks the same rule that made PITCH into "PIT" two lines below.
            auto r = component.getBounds().withHeight (12).translated (0, -13).expanded (7, 0);
            g.drawText (text, r, juce::Justification::centred);
        };

        g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgPrimary));
        drawAbove ("Gain",  controls.volume);
        drawAbove ("Level", controls.fader);     // the channel fader; it was labelled XF, which read as the crossfader
        drawAbove ("Pitch", controls.pitch);
        drawAbove ("Low",   controls.low);
        drawAbove ("Mid",   controls.mid);
        drawAbove ("High",  controls.high);
        drawAbove ("Filter", controls.filter);
        drawAbove ("BPM",   controls.bpm);
        drawAbove ("BEAT",  controls.beatOffset);
        drawAbove ("DOWN",  controls.downbeat);
    }

    using namespace stemdeck::palette;

    // Per-stem FX grid headers (only when a deck's FX tab is active): column
    // labels DR/BA/MU/VO over the filter row, and F/S markers on the far left.
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        if (! paintPerformSurface) continue;
        auto& dc = deckControls[(size_t) i];
        if (dc.activeToolTab != DeckControls::TabFx) continue;
        auto box = deckStemFxBounds[(size_t) i];
        if (box.isEmpty()) continue;
        static const char* cols[4] = { "DR", "BA", "MU", "VO" };
        auto header = box.removeFromTop (9);
        g.setColour (deckAccent (i).withAlpha (0.8f));
        g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
        const int colW = juce::jmax (18, header.getWidth() / 4);
        for (int s = 0; s < 4; ++s)
            g.drawText (cols[s], header.removeFromLeft (colW), juce::Justification::centred);
    }

    // Mixer panel box (left band).
    if (! mixerPanel.getBounds().isEmpty() && ! redoButton.getBounds().isEmpty())
    {
        const auto mixBox = mixerPanel.getBounds().getUnion (redoButton.getBounds()).expanded (10, 8);
        drawPanel (g, mixBox, juce::Colour (kAccent), 10.0f);
    }

    // Labels above the top-row sliders.
    g.setColour (juce::Colour (kTextMuted));
    g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
    auto sliderLabel = [&] (const juce::String& t, juce::Component& c)
    {
        if (c.isVisible() && ! c.getBounds().isEmpty())
            g.drawText (t, c.getBounds().withHeight (12).translated (0, -13), juce::Justification::centred);
    };
    if (! projectToolbarBounds.contains (masterBpm.getBounds()))
    {
        sliderLabel ("Tempo", masterBpm);
        // "Off" alone said nothing; it is the project key.
        sliderLabel ("Key", masterKey);
    }
    sliderLabel ("MASTER GAIN",  master);
    sliderLabel ("FILT",         masterFilter);
    sliderLabel ("LIMIT",        limiter);
    sliderLabel ("MIC GAIN",     micGain);

    // Per-deck meters remain available on the channel cards. The old duplicate bank
    // beside the fixed A/C↔B/D crossfader is intentionally retired.
    for (int d = 0; d < MainPluginProcessor::numDecks; ++d)
    {
        if (! paintPerformSurface) continue;
        const auto mb = deckMeterBounds[(size_t) d];
        if (mb.isEmpty()) continue;
        const auto r = mb.toFloat();
        g.setColour (juce::Colour (stemdeck::tokens::bgWell));
        g.fillRoundedRectangle (r, 3.0f);

        auto barZone = r.reduced (2.0f).withTrimmedBottom (11.0f);   // reserve bottom for the letter
        const float peak = juce::jmax (processorRef.getDeckPeak (d, 0), processorRef.getDeckPeak (d, 1));
        const float db   = juce::Decibels::gainToDecibels (peak, -40.0f);
        const float norm = juce::jmap (juce::jlimit (-40.0f, 0.0f, db), -40.0f, 0.0f, 0.0f, 1.0f);
        const int   nSeg = 9;
        const int   lit  = (int) std::round (norm * (float) nSeg);
        const float segGap = 1.5f;
        const float segH = (barZone.getHeight() - segGap * (nSeg - 1)) / (float) nSeg;
        const auto accent = deckAccent (d);
        for (int seg = 0; seg < nSeg; ++seg)
        {
            const float frac = (float) (seg + 1) / (float) nSeg;
            juce::Colour c = frac > 0.9f ? juce::Colour (kDanger)
                           : frac > 0.7f ? stemdeck::tokens::c (stemdeck::tokens::warn) : accent;
            g.setColour (seg < lit ? c : c.withAlpha (0.12f));
            const float y = barZone.getBottom() - (float) (seg + 1) * segH - (float) seg * segGap;
            g.fillRoundedRectangle (barZone.getX(), y, barZone.getWidth(), segH, 1.0f);
        }
        // Deck letter + crossfader-side indicator ("<" A/C, "=" centre, ">" B/D).
        // Clicking the meter cycles the side.
        const int   side = processorRef.getDeckCfSide (d);
        const char* mark = side == 0 ? "<" : side == 2 ? ">" : "=";
        g.setColour (accent.withAlpha (lit > 0 ? 0.95f : 0.5f));
        g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
        g.drawText (juce::String::charToString ((juce::juce_wchar) ('A' + d)) + " " + mark,
                    r.withTop (r.getBottom() - 11.0f), juce::Justification::centred);
    }

    // Focused deck marker: a 1px accent edge along the top of its column. Focus is
    // shown by emphasis, not by resizing, so the four decks stay lined up.
    if (paintPerformSurface && ! deckPanelBounds[(size_t) focusedDeck].isEmpty())
    {
        const auto fb = deckPanelBounds[(size_t) focusedDeck].toFloat();
        g.setColour (deckAccent (focusedDeck).withAlpha (0.9f));
        g.fillRoundedRectangle (fb.getX() + 2.0f, fb.getY(), fb.getWidth() - 4.0f, 2.0f, 1.0f);
    }

    // ── Secondary deck monitors ───────────────────────────────────────────────
    for (int i = 0; i < MainPluginProcessor::numDecks; ++i)
    {
        if (! paintPerformSurface) continue;
        const auto sb = deckCollapsedBounds[(size_t) i];
        if (sb.isEmpty()) continue;
        const bool loaded = deckHasContent (i);
        const bool playing = processorRef.parameters().getRawParameterValue (
            deckPrefix (i) + "Play")->load() > 0.5f;
        const auto accent = deckAccent (i);
        const auto stateAccent = processorRef.isMasterRecording()
                               ? juce::Colour (stemdeck::tokens::meterHot)
                               : playing ? juce::Colour (stemdeck::tokens::stemBas)
                                         : juce::Colour (stemdeck::tokens::borderSubtle);
        const float dim = loaded ? 1.0f : 0.4f;
        const auto r = sb.toFloat();

        g.setColour (stemdeck::tokens::c (stemdeck::tokens::bgPanel2));
        g.fillRoundedRectangle (r, stemdeck::tokens::radiusControl);
        // Flat state marker (playing / recording) along the top edge, in place
        // of the old full outline.
        if (playing || processorRef.isMasterRecording())
        {
            g.setColour (stateAccent);
            g.fillRoundedRectangle (r.getX() + 6.0f, r.getY(), r.getWidth() - 12.0f, 2.0f, 1.0f);
        }

        // Persistent identity rail + deck badge.
        g.setColour (accent.withAlpha (dim));
        g.fillRoundedRectangle (r.getX() + 5.0f, r.getY() + 6.0f, 2.0f, r.getHeight() - 12.0f, 1.0f);
        auto badge = juce::Rectangle<int> (sb.getX() + 12, sb.getY() + 12, 20, 20);
        g.fillRoundedRectangle (badge.toFloat(), 4.0f);
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::barText));
        g.setFont (juce::FontOptions (11.0f, juce::Font::bold));
        g.drawText (juce::String::charToString ((juce::juce_wchar) ('A' + i)),
                    badge, juce::Justification::centred);

        // Track identity and live analysis sit above the waveform instead of
        // being squeezed into a one-line chip.
        auto info = juce::Rectangle<int> (sb.getX() + 38, sb.getY() + 8,
                                          sb.getWidth() - 46, 54);
        const auto file = juce::File (processorRef.getDeckPath (i))
                              .getFileNameWithoutExtension();
        g.setColour (juce::Colour (stemdeck::tokens::fgPrimary).withAlpha (dim));
        g.setFont (juce::FontOptions (11.0f, juce::Font::bold));
        g.drawText (file.isNotEmpty() ? file : juce::String ("Empty channel"),
                    info.removeFromTop (18), juce::Justification::centredLeft, true);

        auto analysis = info.removeFromTop (18);
        g.setColour (juce::Colour (stemdeck::tokens::fgSecondary).withAlpha (dim));
        g.setFont (stemdeck::tokens::numeric (10.5f, true));
        g.drawText (loaded ? juce::String ((float) deckControls[(size_t) i].bpm.getValue(), 1) + " BPM"
                           : juce::String ("-- BPM"),
                    analysis.removeFromLeft (juce::jmax (54, analysis.getWidth() * 58 / 100)),
                    juce::Justification::centredLeft);
        const auto keyTxt = processorRef.getDeckKeyInfo (i).upToFirstOccurrenceOf (" ", false, false);
        g.setColour (accent.withAlpha (dim));
        g.drawText ((loaded && keyTxt.isNotEmpty() && keyTxt != "Key:") ? keyTxt : juce::String ("--"),
                    analysis, juce::Justification::centredRight);

        g.setColour ((playing ? juce::Colour (stemdeck::tokens::stemBas)
                              : juce::Colour (stemdeck::tokens::fgMuted)).withAlpha (0.9f));
        g.setFont (juce::FontOptions (8.0f, juce::Font::bold)
                       .withKerningFactor (stemdeck::tokens::trackLabel));
        g.drawText (playing ? "ON AIR" : "STANDBY",
                    info.withWidth (juce::jmax (0, info.getWidth() - 90)),
                    juce::Justification::centredLeft);

        // Essential mix controls at the bottom remain labelled and reachable.
        auto footer = sb.reduced (10, 8).removeFromBottom (98);
        const int half = footer.getWidth() / 2;
        auto labels = footer.removeFromTop (14);
        g.setColour (accent.withAlpha (0.76f));
        g.setFont (juce::FontOptions (8.0f, juce::Font::bold)
                       .withKerningFactor (stemdeck::tokens::trackLabel));
        g.drawText ("FILTER", labels.removeFromLeft (half),
                    juce::Justification::centred);
        g.drawText ("LEVEL", labels, juce::Justification::centred);
    }

    // Empty decks are already reduced to a single actionable load surface in
    // resized(). No scrim is needed: the old overlay made even the primary empty
    // action look disabled, which is the opposite of progressive disclosure.
}
