// MainPluginEditor — MIDI learn targets and context menus.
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

static int keyboardCommandForControl (const juce::String& targetName)
{
    if (targetName == "Performance Safe Mode") return 47;
    if (targetName.startsWith ("Pad "))
    {
        const int pad = targetName.fromFirstOccurrenceOf ("Pad ", false, false).getIntValue();
        if (juce::isPositiveAndBelow (pad - 1, PadBank::numPads)) return 100 + pad;
    }
    if (! targetName.startsWith ("Deck ") || targetName.length() < 8) return 0;
    const int deck = (int) targetName[5] - (int) 'A';
    if (! juce::isPositiveAndBelow (deck, MainPluginProcessor::numDecks)) return 0;
    const auto action = targetName.substring (7);
    int actionId = -1;
    if (action == "Play") actionId = 0;
    else if (action == "Cue") actionId = 1;
    else if (action == "Loop") actionId = 2;
    else if (action.startsWith ("Hot Cue "))
    {
        const int cue = action.fromFirstOccurrenceOf ("Hot Cue ", false, false).getIntValue();
        if (juce::isPositiveAndBelow (cue - 1, MainPluginProcessor::numHotCues)) actionId = 2 + cue;
    }
    return actionId >= 0 ? 200 + deck * 16 + actionId : 0;
}

void MainPluginEditor::setupMidiContextTargets()
{
    auto& midi = processorRef.getMidiMapping();
    // One recursive listener is both cheaper and safer than installing the editor
    // into every slider/button listener list. Target identity remains attached to
    // the actual event component below.
    addMouseListener (this, true);
    auto bind = [] (juce::Component& component, const juce::String& type,
                    const juce::String& target)
    {
        component.getProperties().set ("stemdeckMidiTargetType", type);
        component.getProperties().set ("stemdeckMidiTarget", target);
    };
    auto bindCc = [&] (juce::Component& component, const juce::String& target)
    {
        if (midi.ccTargetForName (target) >= 0) bind (component, "cc", target);
    };
    auto bindNote = [&] (juce::Component& component, const juce::String& target)
    {
        if (midi.noteTargetForName (target) >= 0) bind (component, "note", target);
    };

    bindCc (crossfader, "Crossfader");
    bindCc (masterBpm, "Master BPM");
    bindCc (master, "Master Volume");
    bindCc (masterFilter, "Master Filter");
    bindCc (limiter, "Limiter Ceiling");
    bindCc (micGain, "Mic Gain");

    static const char* const masterStemNames[4] = { "Drums", "Bass", "Music", "Vocals" };
    for (int stem = 0; stem < 4; ++stem)
        bindCc (masterStemGains[(size_t) stem],
                "Master " + juce::String (masterStemNames[stem]) + " Stem");

    for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
    {
        auto& controls = deckControls[(size_t) deck];
        const auto label = deckLabel (deck);
        bindCc (controls.volume, label + " Volume");
        bindCc (controls.fader, label + " Fader");
        bindCc (controls.filter, label + " Filter");
        bindCc (controls.low, label + " Low");
        bindCc (controls.mid, label + " Mid");
        bindCc (controls.high, label + " High");
        bindCc (controls.pitch, label + " Pitch");
        bindCc (controls.reverbMix, label + " Reverb");
        bindCc (controls.echoMix, label + " Echo");
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
        {
            const auto stem = DeckPlayer::stemLaneLabel (lane);
            const auto fxLane = (size_t) (lane - DeckPlayer::drumsStem);
            bindCc (controls.stemGains[(size_t) lane], label + " " + stem + " Stem");
            bindCc (controls.stemFilt[fxLane], label + " " + stem + " Filter");
            bindCc (controls.stemSend[fxLane], label + " " + stem + " Send");
            bindCc (controls.stemPitch[fxLane], label + " " + stem + " Pitch");
        }
        bindNote (controls.play, label + " Play");
        bindNote (controls.cue, label + " Cue");
        bindNote (controls.loopToggle, label + " Loop");
        for (int cue = 0; cue < MainPluginProcessor::numHotCues; ++cue)
            bindNote (controls.hotCues[(size_t) cue],
                      label + " Hot Cue " + juce::String (cue + 1));
    }

    for (int pad = 0; pad < PadBank::numPads; ++pad)
    {
        bindCc (pads[(size_t) pad].gain, "Pad " + juce::String (pad + 1) + " Gain");
        bindNote (pads[(size_t) pad].trigger, "Pad " + juce::String (pad + 1));
    }
    bindNote (safeModeButton, "Performance Safe Mode");
}

void MainPluginEditor::showMidiTargetContextMenu (
    const juce::String& type, const juce::String& targetName, juce::Component* anchor)
{
    auto& midi = processorRef.getMidiMapping();
    const bool isCc = type == "cc";
    const int target = isCc ? midi.ccTargetForName (targetName)
                            : midi.noteTargetForName (targetName);
    if (target < 0) return;
    const int controller = isCc ? midi.ccForTarget (target)
                                : midi.noteForTarget (target);
    const int channel = isCc ? midi.ccChannelForTarget (target)
                             : midi.noteChannelForTarget (target);

    juce::PopupMenu menu;
    menu.addSectionHeader (targetName);
    if (controller >= 0)
        menu.addItem (-1, (isCc ? "CC " : "Note ") + juce::String (controller)
                         + (channel > 0 ? "  ·  Ch " + juce::String (channel)
                                        : "  ·  Any channel"), false);
    menu.addItem (1, isCc ? "Learn: move a knob or fader on your controller"
                          : "Learn: press a pad or button on your controller");
    menu.addItem (2, "Forget the controller link", controller >= 0);
    const int keyboardCommand = isCc ? 0 : keyboardCommandForControl (targetName);
    if (keyboardCommand > 0)
    {
        menu.addSeparator();
        const auto shortcut = keyboardShortcuts.descriptionFor (keyboardCommand);
        menu.addItem (5, shortcut.isNotEmpty()
                           ? "Key: " + shortcut
                           : "Choose a key...");
    }
    if (isCc)
    {
        menu.addSeparator();
        menu.addItem (3, "Reset to default");
        menu.addItem (4, "Copy value");
    }

    juce::Component::SafePointer<MainPluginEditor> safe (this);
    stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (anchor),
        [safe, isCc, target, targetName, keyboardCommand, anchor] (int result)
        {
            if (safe == nullptr || result <= 0) return;
            auto& mapping = safe->processorRef.getMidiMapping();
            if (result == 1)
            {
                if (isCc) mapping.beginLearnCc (target);
                else      mapping.beginLearnNote (target);
                safe->libraryMetaLabel.setText (
                    "MIDI learn: " + targetName + " — "
                        + (isCc ? "move a hardware control" : "press a hardware button"),
                    juce::dontSendNotification);
                safe->midiLearnButton.setButtonText (u8 ("Learn\xe2\x80\xa6"));
            }
            else if (result == 2)
            {
                mapping.clearTarget (isCc, target);
                safe->libraryMetaLabel.setText ("Cleared MIDI mapping for " + targetName,
                                                juce::dontSendNotification);
            }
            else if (result == 5 && keyboardCommand > 0)
            {
                safe->beginShortcutCapture (keyboardCommand, anchor);
            }
            else if (isCc)
            {
                if (auto* parameter = mapping.ccParameter (target))
                {
                    if (result == 3)
                        parameter->setValueNotifyingHost (parameter->getDefaultValue());
                    else if (result == 4)
                        juce::SystemClipboard::copyTextToClipboard (
                            parameter->getText (parameter->getValue(), 64));
                }
            }
        });
}

void MainPluginEditor::updateMidiLearnUI()
{
    auto& midi = processorRef.getMidiMapping();

    // If a learn is already in progress, a second click cancels it.
    if (midi.isLearning())
    {
        midi.cancelLearn();
        libraryMetaLabel.setText ("MIDI learn cancelled", juce::dontSendNotification);
        return;
    }

    juce::PopupMenu menu;
    menu.addSectionHeader ("MIDI learn (turn your controller on in Audio setup first)");

    constexpr int kCcBase   = 1;
    constexpr int kNoteBase = 1000;
    constexpr int kExport   = 9997;
    constexpr int kImport   = 9998;
    constexpr int kClearAll = 9999;

    juce::PopupMenu cont, globalCc, padCc;
    std::array<juce::PopupMenu, MainPluginProcessor::numDecks> deckCc;
    for (int i = 0; i < midi.numCc(); ++i)
    {
        const int cc = midi.ccForTarget (i);
        const int channel = midi.ccChannelForTarget (i);
        const auto name = midi.ccName (i);
        const auto suffix = cc >= 0
            ? "   [CC " + juce::String (cc)
                + (channel > 0 ? " / Ch " + juce::String (channel) : juce::String()) + "]"
            : u8 ("   [\xe2\x80\x94]");
        auto* destination = &globalCc;
        for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
            if (name.startsWith (deckLabel (deck) + " ")) destination = &deckCc[(size_t) deck];
        if (name.startsWith ("Pad ")) destination = &padCc;
        destination->addItem (kCcBase + i, name + suffix);
    }
    cont.addSubMenu ("Master & global", globalCc);
    for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
        cont.addSubMenu (stemdeck::channelLetterLabel (deck), deckCc[(size_t) deck]);
    cont.addSubMenu ("Performance pads", padCc);
    menu.addSubMenu ("Continuous  (move a knob / fader)", cont);

    juce::PopupMenu trig, globalNotes, padNotes;
    std::array<juce::PopupMenu, MainPluginProcessor::numDecks> deckNotes;
    for (int i = 0; i < midi.numNote(); ++i)
    {
        const int n = midi.noteForTarget (i);
        const int channel = midi.noteChannelForTarget (i);
        const auto name = midi.noteName (i);
        const auto suffix = n >= 0
            ? "   [Note " + juce::String (n)
                + (channel > 0 ? " / Ch " + juce::String (channel) : juce::String()) + "]"
            : u8 ("   [\xe2\x80\x94]");
        auto* destination = &globalNotes;
        for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
            if (name.startsWith (deckLabel (deck) + " ")) destination = &deckNotes[(size_t) deck];
        if (name.startsWith ("Pad ")) destination = &padNotes;
        destination->addItem (kNoteBase + i, name + suffix);
    }
    trig.addSubMenu ("Global safety", globalNotes);
    for (int deck = 0; deck < MainPluginProcessor::numDecks; ++deck)
        trig.addSubMenu (stemdeck::channelLetterLabel (deck), deckNotes[(size_t) deck]);
    trig.addSubMenu ("Performance pads", padNotes);
    menu.addSubMenu ("Triggers  (press a pad / button)", trig);

    menu.addSeparator();
    menu.addItem (kExport, "Save controller map...", midi.hasBindings());
    menu.addItem (kImport, "Open controller map...");
    menu.addItem (kClearAll, "Forget every controller link");

    stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&anchorFor (midiLearnButton)),
        [safe = juce::Component::SafePointer<MainPluginEditor> (this)] (int result)
        {
            if (safe == nullptr || result <= 0) return;
            auto& m = safe->processorRef.getMidiMapping();

            if (result == kExport)
            {
                auto chooser = std::make_shared<juce::FileChooser> (
                    "Export Songboard controller preset",
                    juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
                        .getChildFile ("Songboard Controller.sdmidimap"),
                    "*.sdmidimap");
                chooser->launchAsync (juce::FileBrowserComponent::saveMode
                                      | juce::FileBrowserComponent::canSelectFiles,
                    [safe, chooser] (const juce::FileChooser& fc)
                    {
                        if (safe == nullptr) return;
                        auto file = fc.getResult();
                        if (file.getFullPathName().isEmpty()) return;
                        if (! file.hasFileExtension ("sdmidimap"))
                            file = file.withFileExtension ("sdmidimap");
                        const bool ok = file.replaceWithText (
                            safe->processorRef.getMidiMapping().serializeNamedPreset (
                                file.getFileNameWithoutExtension()));
                        safe->libraryMetaLabel.setText (
                            ok ? "Exported controller preset " + file.getFileName()
                               : "Could not export controller preset",
                            juce::dontSendNotification);
                    });
                return;
            }

            if (result == kImport)
            {
                auto chooser = std::make_shared<juce::FileChooser> (
                    "Import Songboard controller preset",
                    juce::File::getSpecialLocation (juce::File::userDocumentsDirectory),
                    "*.sdmidimap");
                chooser->launchAsync (juce::FileBrowserComponent::openMode
                                      | juce::FileBrowserComponent::canSelectFiles,
                    [safe, chooser] (const juce::FileChooser& fc)
                    {
                        if (safe == nullptr) return;
                        const auto file = fc.getResult();
                        if (! file.existsAsFile()) return;
                        juce::String error;
                        const bool ok = safe->processorRef.getMidiMapping()
                                            .deserializeNamedPreset (
                                                file.loadFileAsString(), error);
                        safe->libraryMetaLabel.setText (
                            ok ? "Loaded controller preset " + file.getFileName()
                               : "Controller preset failed: " + error,
                            juce::dontSendNotification);
                    });
                return;
            }

            if (result == kClearAll)
            {
                m.clearAll();
                safe->libraryMetaLabel.setText ("All MIDI mappings cleared",
                                                juce::dontSendNotification);
                return;
            }

            if (result >= kNoteBase)
            {
                const int idx = result - kNoteBase;
                if (! juce::isPositiveAndBelow (idx, m.numNote())) return;
                m.beginLearnNote (idx);
                safe->libraryMetaLabel.setText (
                    "MIDI learn: press a pad for \"" + m.noteName (idx)
                        + u8 ("\"\xe2\x80\xa6"),
                    juce::dontSendNotification);
            }
            else
            {
                const int idx = result - kCcBase;
                if (! juce::isPositiveAndBelow (idx, m.numCc())) return;
                m.beginLearnCc (idx);
                safe->libraryMetaLabel.setText (
                    "MIDI learn: move a control for \"" + m.ccName (idx)
                        + u8 ("\"\xe2\x80\xa6"),
                    juce::dontSendNotification);
            }
            safe->midiLearnButton.setButtonText (u8 ("Learn\xe2\x80\xa6"));
        });
}
