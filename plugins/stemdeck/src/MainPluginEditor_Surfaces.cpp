#include "MainPluginEditor.h"

// One persistent output dock. Opening FX detail must never hide stems or health.
void MainPluginEditor::layoutMasterOutputDock()
{
    auto body = masterOutBounds.reduced (10, 7);
    body.removeFromTop (20);
    const int width = body.getWidth();
    masterRecordingBounds = body.removeFromLeft (width * 17 / 100);
    body.removeFromLeft (8);
    auto stems = body.removeFromLeft (width * 27 / 100);
    body.removeFromLeft (8);
    masterActionsBounds = body.removeFromRight (width * 21 / 100);
    body.removeFromRight (8);

    stems.removeFromTop (17);
    masterStemSummaryBounds = stems.removeFromBottom (17);
    const int stemW = stems.getWidth() / 4;
    // Presentation order differs from the persisted DSP indices. Never reorder IDs.
    static constexpr int order[] { 3, 0, 1, 2 };
    for (int visual = 0; visual < 4; ++visual)
    {
        const auto index = (size_t) order[visual];
        auto cell = (visual == 3 ? stems : stems.removeFromLeft (stemW)).reduced (2, 0);
        masterStemCellBounds[index] = cell;
        auto controls = cell.reduced (5, 3);
        controls.removeFromTop (12);
        controls.removeFromRight (4);
        controls.removeFromBottom (24);
        auto switches = cell.reduced (2, 3).removeFromBottom (24);
        masterStemGains[index].setVisible (true);
        masterStemGains[index].setBounds (controls);
        masterStemMutes[index].setVisible (true);
        masterStemSolos[index].setVisible (true);
        masterStemMutes[index].setBounds (switches.removeFromLeft (switches.getWidth() / 2).reduced (1, 0));
        masterStemSolos[index].setBounds (switches.reduced (1, 0));
    }

    auto output = body;
    output.removeFromTop (17);
    masterMeterBounds = output.removeFromLeft (64).reduced (0, 5);
    output.removeFromLeft (8);
    auto gains = output.removeFromTop (40);
    master.setVisible (true);
    limiter.setVisible (true);
    master.setBounds (gains.removeFromTop (24).reduced (2, 0));
    limiter.setBounds (gains.withTrimmedLeft (45).reduced (2, 0));
    output.removeFromTop (4);
    auto target = output.removeFromTop (24);
    aiMasterButton.setVisible (true);
    aiMasterMode.setVisible (true);
    aiMasterAmount.setVisible (true);
    aiMasterButton.setBounds (target.removeFromLeft (58));
    target.removeFromLeft (4);
    aiMasterAmount.setBounds (target.removeFromRight (24));
    target.removeFromRight (4);
    aiMasterMode.setBounds (target);
    output.removeFromTop (4);
    masterLufsBounds = output.removeFromTop (masterOutBounds.getHeight() < 178 ? 26 : 34);
    masterCorrelationBounds = {}; // Numerical correlation remains in detail scope.
    masterSignalFlowBounds = {};
    masterTempoBounds = {};

    auto actions = masterActionsBounds;
    actions.removeFromTop (17);
    auto row = actions.removeFromTop (25);
    masterTapButton.setVisible (true);
    masterKeyLockButton.setVisible (true);
    masterTapButton.setBounds (row.removeFromLeft (row.getWidth() / 2).reduced (1, 0));
    masterKeyLockButton.setBounds (row.reduced (1, 0));
    actions.removeFromTop (4);
    row = actions.removeFromTop (25);
    const int buttonW = row.getWidth() / 3;
    for (auto* button : { &monitorMonoButton, &monitorDimButton, &monitorMuteButton })
    {
        button->setVisible (true);
        button->setBounds (row.removeFromLeft (buttonW).reduced (1, 0));
    }
    actions.removeFromTop (4);
    row = actions.removeFromTop (27);
    resetMetersButton.setVisible (true);
    resetOutputButton.setVisible (true);
    resetMetersButton.setBounds (row.removeFromLeft (row.getWidth() / 2).reduced (1, 0));
    resetOutputButton.setBounds (row.reduced (1, 0));
    actions.removeFromTop (2);
    masterFilter.setVisible (true);
    masterFilter.setBounds (actions.removeFromLeft (48).withHeight (juce::jmin (32, actions.getHeight())));
    revealRecordingButton.setVisible (false); revealRecordingButton.setBounds ({});
    reloadIntoDecksButton.setVisible (false); reloadIntoDecksButton.setBounds ({});
}

void MainPluginEditor::paintMasterOutputHealth (juce::Graphics& g)
{
    if (masterOutBounds.isEmpty()) return;
    namespace t = stemdeck::tokens;
    const auto& health = recordingHealthBar.getState();
    // Quiet separators group health, stems, output and monitoring without four
    // competing card frames. This is pure paint: no extra components or timers.
    g.setColour (t::c (t::borderFaint));
    const float top = (float) masterRecordingBounds.getY() + 17.0f;
    const float bottom = (float) masterOutBounds.getBottom() - 20.0f;
    for (const int x : { masterRecordingBounds.getRight() + 3,
                         masterMeterBounds.getX() - 5, masterActionsBounds.getX() - 5 })
        g.drawVerticalLine (x, top, bottom);
    auto label = [&] (juce::Rectangle<int> bounds, const juce::String& text)
    {
        g.setColour (juce::Colour (t::fgSecondary));
        g.setFont (t::ui (10.0f, true));
        g.drawText (text, bounds.withHeight (14), juce::Justification::centredLeft);
    };
    label (masterRecordingBounds, "Recording");
    auto stemHeader = masterStemCellBounds[3];
    label (stemHeader.translated (0, -17).withWidth (masterStemSummaryBounds.getWidth()), "Master stems");
    label (masterMeterBounds.translated (0, -22).withWidth (180), "Output / Post limiter");
    label (masterActionsBounds, "Monitoring");
    g.setColour (t::c (t::fgTertiary));
    g.setFont (t::ui (10.0f));
    g.drawText ("Ceiling", limiter.getBounds().withX (master.getX()).withWidth (43),
                juce::Justification::centredLeft);

    auto rec = masterRecordingBounds.withTrimmedTop (19);
    const auto seconds = (int) health.elapsedSeconds;
    g.setColour (health.recording ? juce::Colour (t::meterHot) : juce::Colour (t::fgPrimary));
    g.setFont (t::numeric (24.0f, true));
    g.drawText (juce::String (seconds / 60).paddedLeft ('0', 2) + ":"
                + juce::String (seconds % 60).paddedLeft ('0', 2), rec.removeFromTop (26),
                juce::Justification::centredLeft);
    auto line = [&] (const juce::String& text, bool warning = false)
    {
        g.setColour (juce::Colour (warning ? t::warn : t::fgSecondary));
        g.setFont (t::ui (11.0f));
        g.drawFittedText (text, rec.removeFromTop (17), juce::Justification::centredLeft, 1);
    };
    line ((health.recording ? "Recording take " : "Next take ") + juce::String (health.takeNumber));
    line (juce::String (health.channelCount) + " capture channels");
    line ("Disk " + (health.diskMinutes >= 0 ? "~" + juce::String (health.diskMinutes) + " min" : juce::String ("unknown")), health.diskMinutes >= 0 && health.diskMinutes < 10);
    line ("Buffer " + juce::String (health.bufferMs, 1) + " ms / CPU " + juce::String (health.cpuLoad * 100.0f, 0) + "%", health.cpuLoad > 0.85f);
    line ("Drops " + juce::String (health.droppedBuffers) + " / Events " + juce::String (health.droppedEvents), health.droppedBuffers > 0 || health.droppedEvents > 0);

    // These are current estimated pre-master contributions, not additive bus peaks.
    // Never colour the post-limiter safety meter as if they prove clipping attribution.
    auto summary = masterStemSummaryBounds.toFloat();
    g.setColour (juce::Colour (t::fgMuted));
    g.setFont (juce::FontOptions (8.0f));
    g.drawText ("EST. CONTRIBUTION / PRE-MASTER", summary.removeFromTop (11), juce::Justification::centredLeft);
    float total = 0.0f;
    for (int i = 0; i < 4; ++i) total += processorRef.getMasterStemPeak (i);
    const juce::uint32 colours[] { t::stemDrm, t::stemBas, t::stemOth, t::stemVox };
    const auto width = summary.getWidth();
    if (total > 0.00001f)
        for (const int i : { 3, 0, 1, 2 })
        {
            g.setColour (juce::Colour (colours[i]));
            g.fillRect (summary.removeFromLeft (width * processorRef.getMasterStemPeak (i) / total));
        }
    auto actionFoot = masterActionsBounds.withTrimmedTop (110).withTrimmedLeft (54);
    label (actionFoot, "Master filter");
    const auto rms = juce::Decibels::gainToDecibels (processorRef.getMasterRms(), -100.0f);
    auto stats = masterOutBounds.reduced (10, 6).removeFromBottom (13);
    stats.removeFromLeft (masterRecordingBounds.getWidth() + 8 + masterStemSummaryBounds.getWidth() + 8);
    stats.setRight (masterActionsBounds.getX() - 8);
    g.setFont (juce::FontOptions (9.0f));
    g.setColour (juce::Colour (t::fgSecondary));
    g.drawFittedText ("RMS " + (rms > -90 ? juce::String (rms, 1) : juce::String ("--"))
        + " / HOLD " + (processorRef.getLivePeakDb() > -90 ? juce::String (processorRef.getLivePeakDb(), 1) : juce::String ("--"))
        + " dBFS / CORR " + juce::String (processorRef.getMasterCorrelation(), 2),
        stats, juce::Justification::centredLeft, 1);
}

// Primary-surface coordination lives outside the already-large editor translation
// unit. The individual views still own their content; this file owns only navigation
// state and the invariant that exactly one primary work surface is active.
void MainPluginEditor::selectPrimarySurface (PrimarySurface surface)
{
    if (toggleLibraryButton.getToggleState())
    {
        toggleLibraryButton.setToggleState (false, juce::dontSendNotification);
        toggleLibrary();
    }
    if (toggleBrowserButton.getToggleState())
    {
        toggleBrowserButton.setToggleState (false, juce::dontSendNotification);
        toggleFileBrowser();
    }

    // Do not toggle the requested destination off and immediately back on. Apart
    // from redundant layout passes, that created two opposing fade animations and
    // intermittently restored the Perform deck rectangles over Replay's toolbar.
    if (surface != PrimarySurface::arranger)
    {
        pianoRollButton.setToggleState (false, juce::dontSendNotification);
        if (pianoRollButton.onClick) pianoRollButton.onClick();
    }
    if (surface != PrimarySurface::mixer)
    {
        mixerButton.setToggleState (false, juce::dontSendNotification);
        if (mixerButton.onClick) mixerButton.onClick();
    }

    switch (surface)
    {
        case PrimarySurface::perform:
            if (navDecksButton.onClick) navDecksButton.onClick();
            break;
        case PrimarySurface::library:
            toggleLibraryButton.setToggleState (true, juce::dontSendNotification);
            toggleLibrary();
            break;
        case PrimarySurface::mixer:
            mixerButton.setToggleState (true, juce::dontSendNotification);
            if (mixerButton.onClick) mixerButton.onClick();
            break;
        case PrimarySurface::arranger:
            pianoRollButton.setToggleState (true, juce::dontSendNotification);
            if (pianoRollButton.onClick) pianoRollButton.onClick();
            break;
        case PrimarySurface::files:
            toggleBrowserButton.setToggleState (true, juce::dontSendNotification);
            toggleFileBrowser();
            break;
    }

    resized();
}

void MainPluginEditor::setMasterDetailVisible (bool visible, bool showAdvanced)
{
    selectPrimarySurface (PrimarySurface::perform);
    masterFocused = visible;
    focusMode = false;
    if (visible)
    {
        advancedVisible = showAdvanced;
        advancedToggle.setToggleState (showAdvanced, juce::dontSendNotification);
        advancedToggle.setButtonText (showAdvanced ? "Less" : "More");
    }
    resized();
    repaint();
}
