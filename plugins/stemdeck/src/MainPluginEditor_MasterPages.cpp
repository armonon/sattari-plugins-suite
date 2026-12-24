// The Master and Tools pages: what they show, and what their controls do. Both sit in
// the same place as the channel page and lead back to wherever they were opened from.
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"
#include "GainScale.h"
#include "ModelAvailability.h"

using namespace sdedit;
namespace blk = stemdeck::blocks;

namespace
{
const char* masterStemId (int displayStem)       // display order to the saved parameter names
{
    static constexpr const char* ids[] { "masterStemVocals", "masterStemDrums", "masterStemBass", "masterStemMusic" };
    return ids[juce::jlimit (0, 3, displayStem)];
}
constexpr const char* kToneIds[] { "master", "masterFxX", "masterFxY", "limiterCeiling", "smartMasterAmount" };
}

bool MainPluginEditor::wantsToolsPage() const  { return isPerformSurfaceActive() && advancedVisible; }
bool MainPluginEditor::wantsMasterPage() const { return isPerformSurfaceActive() && masterFocused && ! advancedVisible; }

juce::Component& MainPluginEditor::anchorFor (juce::Component& usual)
{
    if (toolsPage.isShowing())  return toolsPage.button (blk::BlocksToolsView::learnMidi);
    if (masterPage.isShowing()) return masterPage.putBackButton();
    return usual.isShowing() ? usual : static_cast<juce::Component&> (settingsButton);
}

void MainPluginEditor::layoutMasterPages()
{
    const bool tools = wantsToolsPage(), page = wantsMasterPage();
    const auto area = getLocalBounds().withTop (headerBarBounds.getBottom());
    auto show = [&] (juce::Component& c, bool visible)
    {
        const bool arriving = visible && ! c.isVisible();
        c.setBounds (visible ? area : juce::Rectangle<int>());
        c.setVisible (visible);
        return arriving;
    };
    const bool toolsArrive = show (toolsPage, tools), masterArrives = show (masterPage, page), arriving = toolsArrive || masterArrives;
    fxRack.setVisible (tools);
    fxRack.setBounds (tools ? toolsPage.rackBounds() + toolsPage.getPosition() : juce::Rectangle<int>());
    if (! tools && ! page) return;
    hidePerformSurface();
    if (tools)
    {
        fxRack.setVisible (true);
        fxRack.setBounds (toolsPage.rackBounds() + toolsPage.getPosition());
        fxRack.toFront (false);
    }
    if (arriving)
    {
        refreshMasterPages();
        if (isShowing()) (tools ? static_cast<juce::Component&> (toolsPage) : masterPage).grabKeyboardFocus();
    }
}

void MainPluginEditor::refreshMasterPages()
{
    if (wantsToolsPage() != toolsPage.isVisible() || wantsMasterPage() != masterPage.isVisible()) { resized(); repaint(); return; }
    auto& params = processorRef.parameters();
    auto norm = [&] (const juce::String& id) { auto* p = params.getParameter (id); return p != nullptr ? p->getValue() : 0.0f; };
    auto raw  = [&] (const juce::String& id) { auto* p = params.getRawParameterValue (id); return p != nullptr ? p->load() : 0.0f; };

    if (toolsPage.isVisible())
    {
        using Tools = blk::BlocksToolsView;
        toolsPage.setOn (Tools::onGrid, raw ("beatSync") > 0.5f);
        toolsPage.setOn (Tools::followHost, raw ("hostSync") > 0.5f);
        toolsPage.setOn (Tools::linkStems, raw ("stemLink") > 0.5f);
        toolsPage.setOn (Tools::hearMic, raw ("micMonitor") > 0.5f);
        toolsPage.setOn (Tools::midiKeys, raw ("liveInstrument") > 0.5f);
        toolsPage.setOn (Tools::click, processorRef.isMetronomeEnabled());
        toolsPage.setOn (Tools::duckUnderMic, processorRef.isTalkoverEnabled());
        toolsPage.setOn (Tools::learnMidi, processorRef.getMidiMapping().isLearning());
        bool everyKey = true;
        for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck) everyKey = everyKey && raw (deckPrefix (deck) + "KeyLock") > 0.5f;
        toolsPage.setOn (Tools::keyLockAll, everyKey);
        // Only an app Songboard is loaded into has a tempo to follow.
        const bool alone = processorRef.wrapperType == juce::AudioProcessor::wrapperType_Standalone;
        toolsPage.setAvailable (Tools::followHost, ! alone);
        // Inside another app, that app is the one on the link, and we follow it.
        const bool canLink = alone && stemdeck::TempoLink::available(), linked = processorRef.isTempoLinkEnabled();
        const int others = processorRef.getTempoLinkPeers();
        toolsPage.setOn (Tools::tempoLink, linked);
        toolsPage.setAvailable (Tools::tempoLink, canLink);
        toolsPage.button (Tools::tempoLink).setButtonText (! linked ? "Tempo link" : others == 0 ? "Tempo link: no one yet"
                                                           : "Tempo link: " + juce::String (others) + (others == 1 ? " app" : " apps"));
        toolsPage.button (Tools::tempoLink).setTooltip (
            canLink ? "Share tempo and beat with Ableton Live and other Link apps on this network"
            : alone ? "This build was made without tempo link"
                    : "The app Songboard is loaded in shares its tempo. Turn on Follow the host");
        toolsPage.setAvailable (Tools::audioSetup, alone);
        // A greyed button says why.
        toolsPage.button (Tools::followHost).setTooltip (alone ? "Only when Songboard runs inside another app. Here it runs on its own"
                                                              : "Take the tempo from the app Songboard is loaded in");
        toolsPage.button (Tools::audioSetup).setTooltip (alone ? "Speakers, microphone and MIDI devices"
                                                              : "Songboard is inside another app here, so set audio up in that app");
        toolsPage.button (Tools::crossfadeShape).setButtonText ("Crossfader: " + crossfaderCurve.getText());
        toolsPage.showMic (norm ("micGain"), stemdeck::gainscale::percentTextFromDb (raw ("micGain")));
        const auto learning = processorRef.getMidiMapping().isLearning() ? juce::String ("Move a control on your MIDI controller now.") : juce::String();
        static const auto missing = stemdeck::missingAnalysisWords();
        toolsPage.setStatus (learning.isNotEmpty() ? learning : pluginHostMessage.getText().isNotEmpty() ? pluginHostMessage.getText()
                             : missing.isNotEmpty() ? missing
                             : juce::String (knownHostPlugins.size()) + (knownHostPlugins.size() == 1 ? " plug-in found" : " plug-ins found"));
        return;
    }
    if (! masterPage.isVisible()) return;

    using Page = blk::BlocksMasterView;
    Page::Facts f;
    for (int s = 0; s < blk::kNumStems; ++s)
    {
        const juce::String id (masterStemId (s));
        f.stemNorm[(size_t) s] = norm (id + "Gain");
        f.stemText[(size_t) s] = juce::String (juce::roundToInt (raw (id + "Gain")));
        f.stemMuted[(size_t) s] = raw (id + "Mute") > 0.5f;
        f.stemSolo[(size_t) s] = raw (id + "Solo") > 0.5f;
    }
    for (int t = 0; t < Page::numTones; ++t) f.tone[(size_t) t] = norm (kToneIds[t]);
    const float sweep = raw ("masterFxX") - 0.5f;
    f.toneText[Page::level]      = stemdeck::gainscale::percentTextFromDb (raw ("master"));
    f.toneText[Page::filter]     = std::abs (sweep) < 0.0075f ? "Open" : sweep < 0.0f ? "Highs" : "Lows";
    f.toneText[Page::echo]       = raw ("masterFxY") < 0.005f ? juce::String ("Off") : juce::String (juce::roundToInt (raw ("masterFxY") * 100.0f));
    f.toneText[Page::ceiling]    = juce::String (raw ("limiterCeiling"), 1);
    f.toneText[Page::autoAmount] = juce::String (juce::roundToInt (raw ("smartMasterAmount") * 100.0f));
    f.autoOn = raw ("smartMasterOn") > 0.5f;
    f.autoTarget = juce::roundToInt (raw ("smartMasterMode"));
    f.lufsNow = processorRef.getLiveMomentaryLufs();
    f.lufsWhole = processorRef.getLiveIntegratedLufs();
    f.lufsShort = processorRef.getLiveShortTermLufs();
    f.range = processorRef.getLiveLoudnessRange();
    f.truePeakMaxDb = processorRef.getLiveTruePeakMaxDb();
    f.ceilingDb = raw ("limiterCeiling");
    f.exportTarget = processorRef.getExportLoudnessChoice();
    f.loudestDb = (float) processorRef.getLivePeakDb();
    f.reductionDb = processorRef.getLimiterGrDb();
    f.correlation = processorRef.getMasterCorrelation();
    f.peak = { processorRef.getLiveTruePeakNow (0), processorRef.getLiveTruePeakNow (1) };   // true peak, not sample peak
    f.mono = monitorMonoButton.getToggleState(); f.quieter = monitorDimButton.getToggleState(); f.silent = monitorMuteButton.getToggleState();

    const auto& health = recordingHealthBar.getState();
    const int seconds = (int) health.elapsedSeconds;
    const bool noAudio = uiTimerTick >= 12 && ! audioCallbackHealthy && processorRef.wrapperType == juce::AudioProcessor::wrapperType_Standalone;
    f.recordingWarns = noAudio || health.droppedBuffers > 0 || health.droppedEvents > 0 || health.cpuLoad > 0.85f
                    || (health.diskMinutes >= 0 && health.diskMinutes < 10);
    f.recording = noAudio ? juce::String ("No sound device is running. Open Tools, then Audio setup.")
                : health.recording ? "Recording take " + juce::String (health.takeNumber) + ", " + juce::String (seconds / 60) + ":" + juce::String (seconds % 60).paddedLeft ('0', 2) + "."
                                   : juce::String ("Not recording.");
    if (health.droppedBuffers > 0) f.recording << " " << health.droppedBuffers << " pieces of audio were lost.";
    if (health.droppedEvents > 0) f.recording << " " << health.droppedEvents << " moves were not captured.";
    if (health.cpuLoad > 0.85f) f.recording << " This computer is close to its limit.";
    if (health.diskMinutes >= 0 && (f.recordingWarns || health.recording || health.diskMinutes < 120)) f.recording << " Room for about " << health.diskMinutes << " minutes.";
    masterPage.setFacts (f);
}

void MainPluginEditor::wireMasterPages()
{
    using Page = blk::BlocksMasterView;
    auto set = [this] (const juce::String& id, float value)
    { if (auto* p = processorRef.parameters().getParameter (id)) p->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, value)); };
    auto flip = [this, set] (const juce::String& id)
    { set (id, processorRef.parameters().getRawParameterValue (id)->load() > 0.5f ? 0.0f : 1.0f); refreshMasterPages(); };

    auto& cb = masterPage.callbacks;
    cb.onClose      = [this] { showChannelBoard(); };
    cb.onTools      = [this] { setMasterDetailVisible (true, true); };
    cb.onStemLevel  = [set] (int s, float n) { set (juce::String (masterStemId (s)) + "Gain", n); };
    cb.onStemMute   = [flip] (int s) { flip (juce::String (masterStemId (s)) + "Mute"); };
    cb.onStemSolo   = [flip] (int s) { flip (juce::String (masterStemId (s)) + "Solo"); };
    cb.onTone       = [set] (Page::Tone t, float n) { set (kToneIds[t], n); };
    cb.onToggleAuto = [flip] { flip ("smartMasterOn"); };
    cb.onTarget     = [this, set] (int t)
    {
        if (auto* p = processorRef.parameters().getParameter ("smartMasterMode")) set ("smartMasterMode", p->convertTo0to1 ((float) t));
        refreshMasterPages();
    };
    auto press = [this] (juce::Button& b) { b.setToggleState (! b.getToggleState(), juce::dontSendNotification); if (b.onClick) b.onClick(); refreshMasterPages(); };
    cb.onMono    = [this, press] { press (monitorMonoButton); };
    cb.onQuieter = [this, press] { press (monitorDimButton); };
    cb.onSilent  = [this, press] { press (monitorMuteButton); };
    cb.onExportTarget = [this] (int t)
    {
        processorRef.setExportLoudnessChoice (t);
        refreshMasterPages();
    };
    cb.onRestartLoudness = [this] { processorRef.resetMasterMetering(); refreshMasterPages(); };
    cb.onPutBack = [this] { if (resetOutputButton.onClick) resetOutputButton.onClick(); };
    cb.onExport  = [this] { showExportCenter(); };
    // A double-click goes to the parameter's own resting value, whatever its scale.
    for (int t = 0; t < Page::numTones; ++t)
        if (auto* p = processorRef.parameters().getParameter (kToneIds[t]))
            masterPage.toneSlider ((Page::Tone) t).setDoubleClickReturnValue (true, p->getDefaultValue());
    for (int s = 0; s < blk::kNumStems; ++s)
        if (auto* p = processorRef.parameters().getParameter (juce::String (masterStemId (s)) + "Gain"))
            masterPage.stemSlider (s).setDoubleClickReturnValue (true, p->getDefaultValue());

    toolsPage.onTool = [this] (blk::BlocksToolsView::Tool t) { runTool (t); refreshMasterPages(); };
    toolsPage.onMicLevel = [set] (float n) { set ("micGain", n); };
    if (auto* p = processorRef.parameters().getParameter ("micGain")) toolsPage.micSlider().setDoubleClickReturnValue (true, p->getDefaultValue());
    toolsPage.onClose = [this]
    {
        advancedVisible = false;                                  // back to the page Tools was opened from
        advancedToggle.setToggleState (false, juce::dontSendNotification);
        resized(); repaint();
    };
    addChildComponent (masterPage);
    addChildComponent (toolsPage);
    wireExportPage();
}

void MainPluginEditor::runTool (blk::BlocksToolsView::Tool tool)
{
    using Tools = blk::BlocksToolsView;
    auto flip = [this] (const char* id)
    {
        if (auto* p = processorRef.parameters().getParameter (id)) p->setValueNotifyingHost (p->getValue() > 0.5f ? 0.0f : 1.0f);
    };
    auto press = [] (juce::Button& b, bool isSwitch)
    {
        if (isSwitch) b.setToggleState (! b.getToggleState(), juce::dontSendNotification);
        if (b.onClick) b.onClick();
    };
    switch (tool)
    {
        case Tools::save:            saveProject(); break;
        case Tools::open:            loadProject(); break;
        case Tools::exportMix:       showExportCenter(); break;
        case Tools::history:         showSessionHistory(); break;
        case Tools::findMissing:     repairMissingMedia(); break;
        case Tools::importRekordbox: press (rbxImportButton, false); break;
        case Tools::exportRekordbox: press (rbxExportButton, false); break;
        case Tools::onGrid:          flip ("beatSync"); break;
        case Tools::followHost:      flip ("hostSync"); break;
        case Tools::tempoLink:       shareDeviceDelay();
                                     processorRef.setTempoLinkEnabled (! processorRef.isTempoLinkEnabled()); break;
        case Tools::linkStems:       flip ("stemLink"); break;
        case Tools::hearMic:         flip ("micMonitor"); break;
        case Tools::midiKeys:        flip ("liveInstrument"); break;
        case Tools::matchAll:        syncBpmAll(); syncKeyAll(); break;
        case Tools::keyLockAll:
            keyLockAllButton.setToggleState (! toolsPage.button (Tools::keyLockAll).getToggleState(), juce::dontSendNotification);
            if (keyLockAllButton.onClick) keyLockAllButton.onClick();
            break;
        case Tools::crossfadeShape:
        {
            juce::PopupMenu menu;
            for (int i = 0; i < crossfaderCurve.getNumItems(); ++i)
                menu.addItem (crossfaderCurve.getItemId (i), crossfaderCurve.getItemText (i), true, crossfaderCurve.getItemId (i) == crossfaderCurve.getSelectedId());
            stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (toolsPage.button (Tools::crossfadeShape)),
                [safe = juce::Component::SafePointer<MainPluginEditor> (this)] (int id)
                { if (safe != nullptr && id != 0) { safe->crossfaderCurve.setSelectedId (id); safe->refreshMasterPages(); } });
            break;
        }
        case Tools::scenes:
        {
            juce::PopupMenu menu;
            for (int i = 0; i < MainPluginProcessor::numPerformanceScenes; ++i)
                menu.addItem (1 + i, "Go to scene " + juce::String (i + 1), processorRef.hasPerformanceScene (i));
            menu.addSeparator();
            for (int i = 0; i < MainPluginProcessor::numPerformanceScenes; ++i)
                menu.addItem (101 + i, (processorRef.hasPerformanceScene (i) ? "Replace scene " : "Save as scene ") + juce::String (i + 1));
            menu.addSeparator();
            menu.addItem (200, "Open Flow");
            stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (toolsPage.button (Tools::scenes)),
                [safe = juce::Component::SafePointer<MainPluginEditor> (this)] (int id)
                {
                    if (safe == nullptr || id == 0) return;
                    if (id == 200)     safe->showPerformanceFlow();
                    else if (id > 100) safe->processorRef.capturePerformanceScene (id - 101);
                    else               safe->processorRef.recallPerformanceScene (id - 1);
                });
            break;
        }
        case Tools::click:           processorRef.setMetronomeEnabled (! processorRef.isMetronomeEnabled());
                                     metronomeButton.setToggleState (processorRef.isMetronomeEnabled(), juce::dontSendNotification); break;
        case Tools::duckUnderMic:    processorRef.setTalkoverEnabled (! processorRef.isTalkoverEnabled());
                                     talkoverButton.setToggleState (processorRef.isTalkoverEnabled(), juce::dontSendNotification); break;
        case Tools::learnMidi:       updateMidiLearnUI(); break;
        case Tools::resyncMidi:      processorRef.getMidiMapping().resyncFeedback(); break;
        case Tools::scanPlugins:     runPluginHostScan(); break;
        case Tools::audioSetup:      showAudioSettings(); break;
        case Tools::shortcuts:       showKeyboardShortcutMenu(); break;
        case Tools::healthCheck:     showDiagnostics(); break;
        case Tools::guide:           showOnboarding (true); break;
        case Tools::numTools:        break;
    }
}
