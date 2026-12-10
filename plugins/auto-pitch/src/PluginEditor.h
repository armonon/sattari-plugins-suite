#pragma once

#include <JuceHeader.h>
#include <array>
#include <sattari_audio_core/SattariBranding.h>
#include <sattari_audio_core/SattariLookAndFeel.h>
#include <sattari_audio_core/SattariABRow.h>
#include <sattari_audio_core/SattariPresetManager.h>
#include <sattari_audio_core/SattariKeyMapTimeline.h>
#include "PluginProcessor.h"
#include "StringsUI.h"
#include "OneDial.h"
#include "PitchLens.h"
#include "KeyMapView.h"

class SattariAutoPitchAudioProcessorEditor;

// -----------------------------------------------------------------------------
// KeyButton: ONE tactile control for the whole key story. The face shows the key
// currently in effect + how it's being driven (MANUAL / AUTO / FOLLOW). Clicking
// opens a menu to link AutoKey (auto-detect from the track), Follow Song Key
// (from the master bus), or set any key by hand. Replaces the separate AutoKey /
// Follow toggles + status label with a single button.
// -----------------------------------------------------------------------------
class KeyButton final : public juce::Button
{
public:
    enum class Mode { Manual, Auto, Follow, Map };

    KeyButton() : juce::Button ({})
    {
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        setWantsKeyboardFocus (true);
        setMouseClickGrabsKeyboardFocus (false);
        describe();
    }

    std::function<void()> onLinkAuto;                   // engage AutoKey (and drop Follow)
    std::function<void()> onLinkFollow;                 // engage Follow Song Key (and drop AutoKey)
    std::function<void(int root, int scaleIdx)> onManualKey;  // set key by hand (drops Auto/Follow)

    // `trusted`: the detector's margin passes the same gate the engine uses.
    // `listening`: AutoKey has no trusted verdict yet, so every note is allowed.
    // `songKeyMissing`: Follow Song is on but nothing publishes a song key, so the
    // engine is using the next source in line.
    void setState (Mode m, int root, int scaleIdx, bool isTrusted, bool isListening, bool songKeyMissing)
    {
        if (m == mode && root == rootIdx && scaleIdx == scaleIndex
            && isTrusted == trusted && isListening == listening && songKeyMissing == noSongKey) return;
        mode = m; rootIdx = root; scaleIndex = scaleIdx; trusted = isTrusted; listening = isListening; noSongKey = songKeyMissing;
        describe();
        repaint();
    }

    void paintButton (juce::Graphics&, bool over, bool down) override;
    void clicked() override;

private:
    juce::String keyText() const, statusText() const;
    void describe();

    Mode mode = Mode::Manual;
    int  rootIdx = 9, scaleIndex = 1;
    bool trusted = true, listening = false, noSongKey = false;
};

// -----------------------------------------------------------------------------
// PitchEditTimeline: captured note objects on the host timeline. Drag a block
// vertically to retarget it; right-click toggles correction for that region.
// -----------------------------------------------------------------------------
class PitchEditTimeline final : public juce::Component, public juce::SettableTooltipClient
{
public:
    using Entry = SattariAutoPitchAudioProcessor::PitchEditEntry;
    using HarmonyOverlay = SattariAutoPitchAudioProcessor::HarmonyEditOverlay;
    std::function<void(const Entry&)> onEntryChanged;
    std::function<void(juce::int64, int, int)> onHarmonyChanged;
    std::function<void(juce::int64)> onSelectionChanged;
    std::function<void()> onGestureBegin, onGestureEnd;

    void setData (std::vector<Entry> newEntries, double newPlayhead);
    void setHarmonyOverlays (std::vector<HarmonyOverlay> newOverlays);
    void zoomIn();
    void zoomOut();
    void fitAll();
    juce::int64 selectedId() const noexcept { return selectedEntryId; }
    void showSelection (juce::int64 id)
    {
        if (id == selectedEntryId) return;
        selectedEntryId = id;
        selected = -1;
        for (int i = 0; i < (int) entries.size(); ++i) if (entries[(size_t) i].id == id) selected = i;
        repaint();
    }
    void paint (juce::Graphics&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

private:
    juce::Rectangle<float> entryRect (int index) const;
    int hitEntry (juce::Point<float>) const;
    juce::Rectangle<float> harmonyRect (const HarmonyOverlay&) const;
    float playheadX (double seconds) const;
    int minMidi() const;
    int maxMidi() const;

    std::vector<Entry> entries;
    std::vector<HarmonyOverlay> harmonyOverlays;
    double playheadSec = 0.0;
    double timelineDurationSec = 10.0;
    double viewStartSec = 0.0, viewDurationSec = 10.0;
    bool fitToContent = true;
    int selected = -1;
    juce::int64 selectedEntryId = 0;
    strings::Layer lanes;
    int dragStartTarget = 60;
    float dragStartY = 0.0f;
    int selectedHarmony = -1;
    juce::int64 harmonySourceId = 0;
    float dragRowHeight = 1.0f;
    int harmonyDragTarget = -1;      // last target sent, so a plain click edits nothing
    bool gestureOpen = false;
    void openGesture();
};

// -----------------------------------------------------------------------------
// Editor proper.
// -----------------------------------------------------------------------------
class SattariAutoPitchAudioProcessorEditor final : public juce::AudioProcessorEditor,
#if JucePlugin_Enable_ARA
                                                   public juce::AudioProcessorEditorARAExtension,
#endif
                                                   public juce::FileDragAndDropTarget,
                                                   private juce::Timer
{
public:
    explicit SattariAutoPitchAudioProcessorEditor (SattariAutoPitchAudioProcessor&);
    ~SattariAutoPitchAudioProcessorEditor() override;

    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void resized() override;

    //  Drop a whole song anywhere on the editor: the absorbed Sattari Key analyses
    //  it (key + tempo + detune) and the verdict outranks live detection.
    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void fileDragEnter (const juce::StringArray&, int, int) override;
    void fileDragExit (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray& files, int, int) override;

private:
    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ComboAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;

    void timerCallback() override;
    void styleKnob (juce::Slider& s, bool feature = false);
    void styleCaption (juce::Label& l, const juce::String& text);
    // Caption + value on one line, flat track underneath.
    void styleFine (juce::Slider& s, juce::Label& caption, const juce::String& text);
    void styleMini (juce::Slider& s, juce::Label& caption, const juce::String& text);
    // Dim + disable a control when the current mode makes it inert (idempotent — safe
    // to call every timer tick; JUCE only repaints when the state actually changes).
    void setControlActive (juce::Component& c, bool on);
    void registerFactoryPresets();
    void refreshUserPresets();
    void saveCurrentAsUserPreset();
    void loadTraceFromClipboard();
    // Set an APVTS param by its real value (handles the 0-1 conversion + gesture).
    void setKeyParam (const juce::String& id, float value);

    SattariAutoPitchAudioProcessor& audioProcessor;
    strings::LookAndFeel lookAndFeel;
    juce::TooltipWindow tooltips { this, 650 };

    sattari::presets::SattariPresetManager presetManager;
    sattari::ui::SattariABRow abRow { presetManager };

    // --- Workspaces ---------------------------------------------------------------
    // DIAL | LENS | KEY | HARMONY | EDIT | ADVANCED (POLY has no LENS: the engine
    // does not separate voices, so there is no pitch line to show). One primary
    // workspace at a time; header and footer persist across all of them.
    enum class Workspace { dial, lens, key, harmony, edit, advanced };
    Workspace workspace = Workspace::dial;
    void setWorkspace (Workspace w);
    void layoutDial (juce::Rectangle<int> area);
    void layoutLens (juce::Rectangle<int> area);
    void layoutKey (juce::Rectangle<int> area);
    void layoutHarmony (juce::Rectangle<int> area);
    void layoutEdit (juce::Rectangle<int> area);
    void layoutAdvanced (juce::Rectangle<int> area);
    void updateLive();          // 30 Hz: detector snapshot, dial line, lens trace
    juce::TextButton wsDialButton { "DIAL" }, wsLensButton { "LENS" }, wsKeyButton { "KEY" },
                     wsHarmonyButton { "HARMONY" }, wsEditButton { "EDIT" }, wsAdvancedButton { "ADVANCED" };
    std::vector<std::pair<juce::TextButton*, Workspace>> workspaceTabs;

    // A panel that draws a titled string above each group of its children, or a
    // string below a group that has no title.
    struct CardPanel final : juce::Component
    {
        struct Card { juce::Rectangle<int> bounds; juce::String title; };
        std::vector<Card> cards;
        void paint (juce::Graphics& g) override
        {
            for (const auto& c : cards)
            {
                const float x0 = (float) c.bounds.getX() + 1.0f, x1 = (float) c.bounds.getRight() - 1.0f;
                if (c.title.isEmpty()) { strings::rule (g, x0, x1, (float) c.bounds.getBottom() - 4.0f, strings::faint); continue; }
                g.setColour (strings::quiet);
                g.setFont (strings::caps (12.0f));
                g.drawText (c.title, c.bounds.withTrimmedLeft (1).withHeight (18), juce::Justification::centredLeft, true);
                strings::rule (g, x0, x1, (float) c.bounds.getY() + 22.0f, strings::faint);
            }
        }
    };
    juce::Label headerSummary;             // key - bpm - tuning - confidence, always honest

    //  KEY workspace: the musical-analysis centre. Reads ONLY the shared song
    //  model (songAnalysisCopy) — no analysis logic lives in the UI.
    juce::Component keyPanel;
    juce::Label keyBigLabel, keyMetaLabel, keyAltLabel, keySectionsLabel,
                keyInspectorLabel, keyHintLabel;
    KeyMapView songMapView;
    juce::Label keyChordsLabel, keyModsLabel;
    juce::TextButton followSongMapButton { "Follow song map" };
    std::unique_ptr<ButtonAttachment> followSongMapAttachment;
    //  Region editing: the user's assertion outranks detection, permanently.
    juce::ComboBox regionRootBox, regionScaleBox;
    juce::TextButton regionApplyButton { "SET REGION KEY" };
    int selectedRegionIndex = -1;
    juce::String pendingRegionConfirm;   // survives the model rebuild it triggers

    //  HARMONY workspace.
    CardPanel harmonyPanel;
    juce::ComboBox harmonyModeBox;
    std::unique_ptr<ComboAttachment> harmonyModeAttachment;
    juce::Label harmonyHeaderLabel, harmonyStatusLabel;
    strings::Slider harmonyMix, harmonyLead, harmonyGlide, harmonyHumanPitch,
                 harmonyHumanTime, harmonyVibratoRate, harmonyEnsemble, harmonyEnsembleDepth,
                 harmonyEnsembleRate, harmonyEnsembleSpread,
                 harmonyLowCut, harmonyHighCut;
    juce::TextButton harmonyVoiceOnly { "VOICES ONLY" };
    std::array<juce::Label, 12> harmonyMacroLabels;
    std::array<std::unique_ptr<SliderAttachment>, 12> harmonyMacroAttachments;
    std::unique_ptr<ButtonAttachment> harmonyVoiceOnlyAttachment;
    struct HarmonyVoiceStrip
    {
        juce::TextButton enable, solo;
        juce::ComboBox   role;
        strings::Slider     degrees, octave, level, pan, delay, detune, vibrato, formant;
        juce::Label      caption, readout, levelLabel, panLabel, delayLabel,
                         detuneLabel, vibratoLabel, formantLabel;
        std::unique_ptr<ButtonAttachment> enableAttach, soloAttach;
        std::unique_ptr<ComboAttachment>  roleAttach;
        std::unique_ptr<SliderAttachment> degreesAttach, octaveAttach,
                                          levelAttach, panAttach, delayAttach,
                                          detuneAttach, vibratoAttach, formantAttach;
    };
    std::array<HarmonyVoiceStrip, 4> harmonyVoices;
    double songModelSeenDuration = -1.0;   // repopulate the map only on change
    int    songModelSeenRegions = -1;

    // --- Header and footer --------------------------------------------------------
    juce::TextButton liveModeButton { "LIVE" };    // the low-latency engine, at last in the UI
    std::unique_ptr<ButtonAttachment> liveModeAttachment;
    juce::TextButton extremeLiveButton { "FAST" };
    std::unique_ptr<ButtonAttachment> extremeLiveAttachment;
    juce::ComboBox liveProfile;
    std::unique_ptr<ComboAttachment> liveProfileAttachment;
    juce::Label latencyReadout;                    // reported delay of the ACTIVE engine
    juce::Label songStatusLabel;                   // drop-analysis progress / verdict
    juce::TextButton scanClipButton { "Scan DAW clip" };
    int songModelSeenRevision = -1;
    bool dragActive = false;

    juce::Component basicPanel, lensPanel, editPanel;   // DIAL, LENS, EDIT
    CardPanel proPanel;                                 // ADVANCED

    // --- Header (shared by both tabs) ----------------------------------------
    juce::Label title;
    juce::ComboBox vocalRange, keyRoot, scale, scaleMode;
    juce::Label vocalRangeCaption;
    juce::ComboBox factoryPresets, userPresets;
    juce::TextButton savePresetButton { "Save" };

    // --- Basic tab widgets ---------------------------------------------------
    juce::ToggleButton autoKey { "AutoKey (this track)" };
    juce::ToggleButton followKey { "Follow Song Key (Sattari Key)" };
    // Key control: a big live readout (KeyButton) + a row of three explicit
    // action buttons under it. The readout shows the key + how it's driven +
    // a confidence lock meter; the buttons make every mode a single visible click.
    KeyButton keyButton;
    juce::Label keyHelp, characterCaption;
    juce::TextButton autoDetectBtn { "Auto-detect" }, followSongBtn { "Follow song" }, setKeyBtn { "Set key" };
    // Quality-locked Studio selector. Legacy live parameters remain in the
    // processor so old sessions still deserialize safely.

    juce::Label retuneSpeedCaption, flexTuneCaption, humanizeCaption, styleCaptionLabel;
    strings::Slider retuneSpeed, flexTune, humanize;
    OneDial oneDial { flexTune };       // Amount + note ring + live line
    // Auto Pitch: the five `style` choices. POLY: its four factory workflows,
    // because `style` only shapes the monophonic correction law.
    std::vector<std::unique_ptr<CharacterTile>> characterTiles;
    void loadFactoryWorkflow (int index);
    int  activeCharacter() const;

    // --- Lens ----------------------------------------------------------------
    //  Second views of the same parameters: each has its own attachment.
    PitchLens pitchLens;
    juce::ToggleButton lensCapture { "Capture notes" }, lensUse { "Use edited notes" };
    juce::TextButton lensUndo { "Undo" }, lensRedo { "Redo" };
    strings::Slider lensAmount, lensSpeed, lensTransition, lensFlex, lensHumanize, lensVibrato;
    juce::Label lensAmountCaption, lensSpeedCaption, lensTransitionCaption, lensFlexCaption, lensHumanizeCaption, lensVibratoCaption;
    std::unique_ptr<ButtonAttachment> lensCaptureAttach, lensUseAttach;
    std::unique_ptr<SliderAttachment> lensAmountAttach, lensSpeedAttach, lensTransitionAttach,
                                      lensFlexAttach, lensHumanizeAttach, lensVibratoAttach;
    void refreshPitchEdits();

    // Is the detector snapshot fresh? A stopped host leaves the last one behind.
    SattariAutoPitchAudioProcessor::DebugFrame lastFrame;
    bool frameIsLive = false, noteSliderDrag = false;
    void updateStatus();
    double lastPlayhead = 0.0, lastFrameChange = -100.0, lastPlayheadMove = -100.0;
    unsigned tick = 0;
    // Five real DSP styles are exposed directly. The previous two-position
    // Modern/Classic switch could display "Modern" while a preset had actually
    // selected Natural, Robot, or Big Harmony.
    juce::ComboBox styleSelect;

    // --- Pro tab widgets -----------------------------------------------------
    juce::ToggleButton enableCorrection { "Correction On" }, doNoHarm { "Do No Harm" },
                       formantPreserve  { "Formant Preserve" },
                       polyphonic       { "Polyphonic" };
    // Per-peak polyphonic macro; keeps the selected manual/suite key authority.
    // This is not the whole-beat transpose workflow.
    juce::ToggleButton scaleLock { "Poly Scale Lock" };
    strings::Slider inputGain, outputGain, formantShift;
    juce::Label inputCaption, outputCaption, formantCaption;

    // --- Antares-class behaviour controls (Pro tab) --------------------------
    juce::ToggleButton classicMode { "Hard Tune" };   // instant/robotic retune — distinct from the Style=Classic character
    strings::Slider flexAmt, transition, throat, vibratoKnob;
    strings::Slider addVibrato, vibratoRate, vibratoOnset, referenceDetune;
    juce::Label addVibratoCaption, vibratoRateCaption, vibratoOnsetCaption, referenceDetuneCaption;
    juce::ToggleButton followReference { "Follow song reference" };
    juce::ToggleButton midiTarget { "Target notes from MIDI" };
    // Poly Harmony amount — adds an in-key diatonic-3rd voice in Polyphonic mode.
    strings::Slider polyHarmonyKnob;
    juce::Label  polyHarmonyCaption;
    // Poly high-end (instrumentals): follow tonal overtones up into the top end so the
    // highs land in key, and protect percussive/noise content while doing it.
    strings::Slider highTrackKnob, tonalFocusKnob;
    juce::Label  highTrackCaption, tonalFocusCaption;
    juce::Label flexAmtCaption, transitionCaption, throatCaption, vibratoCaption;

    // --- Transpose to Key (Pro tab): whole-mix musical transpose for beats/instruments
    juce::ToggleButton transposeMode { "Transpose to Key (whole mix)" };
    strings::Slider transposeSemis;
    juce::Label transposeCaption, transposeReadout;
    juce::TextButton matchKeyButton { "Match Key" };

    // --- New engine / detector controls (Pro tab) ----------------------------
    juce::ToggleButton neuralPitch { "Neural Pitch" };
    juce::TextButton loadTraceButton { "Load trace JSON" };
    juce::TextButton midiLearnButton { "MIDI Learn..." };
    juce::Label traceStatus, keyDetectionStatus;

    // Track Key Map (Pro tab) — scan a song to build a key timeline that the
    // live correction follows.
    juce::TextButton scanTrackButton { "Scan Track..." };
    juce::TextButton clearMapButton  { "Clear Map" };
    juce::ToggleButton useKeyMap     { "Use Key Map" };
    juce::Label keyMapStatusLabel;
    // Visual key map: the song's waveform with its detected key sections. Refetched
    // only when the map changes (tracked by these three), playhead moved every tick.
    KeyMapView keyMapTimeline;
    bool         keyMapShown     = false;
    int          keyMapShownSegs = -1;
    juce::String keyMapShownFile;
    std::unique_ptr<juce::FileChooser> trackFileChooser;
    std::unique_ptr<ButtonAttachment> useKeyMapAttach;

    // --- Edit tab ------------------------------------------------------------
    PitchEditTimeline pitchEditTimeline;
    juce::ToggleButton capturePitchEdits { "Capture notes" };
    juce::ToggleButton usePitchEdits { "Use edited notes" };
    juce::ToggleButton graphTimeCorrection { "Time correction" };
    juce::TextButton clearPitchEdits { "Clear" }, undoPitchEdit { "Undo" }, redoPitchEdit { "Redo" },
                     splitPitchEdit { "Split" }, joinPitchEdit { "Join" }, deletePitchEdit { "Delete" },
                     zoomInPitchEdit { "+" }, zoomOutPitchEdit { "-" }, fitPitchEdit { "Fit" };
    strings::Slider objectAmount, objectRetune, objectTransition, objectHumanize, objectVibrato,
                 objectFormant, objectTime, objectGain;
    juce::Label objectAmountLabel, objectRetuneLabel, objectTransitionLabel, objectHumanizeLabel, objectVibratoLabel,
                objectFormantLabel, objectTimeLabel, objectGainLabel;
    juce::Label pitchEditHelp, pitchEditStatus;
    int pitchEditShownRevision = -1;
    juce::int64 selectedPitchEditId = 0;
    PitchEditTimeline::Entry selectedPitchEdit;
    bool syncingPitchEditControls = false;
    std::unique_ptr<ButtonAttachment> capturePitchEditsAttach, usePitchEditsAttach, graphTimeCorrectionAttach;
    void selectPitchEdit (juce::int64 id);
    void updateSelectedPitchEdit();

    void onScanTrackClicked();

    // --- APVTS attachments ---------------------------------------------------
    std::unique_ptr<ComboAttachment> vocalRangeAttach, keyRootAttach, scaleAttach, scaleModeAttach, styleAttach;
    std::unique_ptr<SliderAttachment> retuneSpeedAttach, flexTuneAttach, humanizeAttach,
                                       inputGainAttach, outputGainAttach, formantShiftAttach;
    std::unique_ptr<ButtonAttachment> autoKeyAttach, followKeyAttach,
                                       enableCorrectionAttach, doNoHarmAttach, formantPreserveAttach,
                                       polyphonicAttach, classicModeAttach;
    std::unique_ptr<SliderAttachment> flexAmtAttach, transitionAttach, throatAttach, vibratoAttach,
                                      addVibratoAttach, vibratoRateAttach, vibratoOnsetAttach,
                                      referenceDetuneAttach;
    std::unique_ptr<ButtonAttachment> neuralPitchAttach, transposeModeAttach,
                                      followReferenceAttach, midiTargetAttach;
    std::unique_ptr<SliderAttachment> transposeSemisAttach;
    std::unique_ptr<SliderAttachment> polyHarmonyAttach, highTrackAttach, tonalFocusAttach;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SattariAutoPitchAudioProcessorEditor)
};
