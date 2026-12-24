#pragma once

#include <JuceHeader.h>
#include <map>
#include <sattari_audio_core/SattariBranding.h>
#include <sattari_audio_core/SattariLookAndFeel.h>
#include <sattari_audio_core/SattariPresetManager.h>
#include "BarGrid.h"
#include "EditHistory.h"
#include "DeckPlayer.h"
#include "MainPluginProcessor.h"
#include "MixerSection.h"
#include "MixerView.h"
#include "SessionView.h"
#include "ArrangementView.h"
#include "ToolbarIcons.h"
#include "MusicLibraryView.h"
#include "PianoRollView.h"
#include "MidiPerformance.h"
#include "DrumExtractor.h"
#include "MelodyExtractor.h"
#include "NeuralTranscriber.h"
#include "RekordboxIO.h"
#include "StemDeckLookAndFeel.h"
#include "WaveformDisplay.h"
#include "DeckStrip.h"
#include "StemGainKnob.h"
#include "GainScale.h"
#include "CamelotWheel.h"
#include "WaveformRegion.h"
#include "BlocksPerformView.h"
#include "BlocksArrangeView.h"
#include "BlocksChannelView.h"
#include "BlocksMasterView.h"
#include "BlocksToolsView.h"
#include "BlocksExportView.h"
#include "MixTracklist.h"
#include "BlocksTrackToolsView.h"
#include "BlocksSourceView.h"
#include "TempoPanel.h"
#include "SessionModel.h"
#include "SattariFxRack.h"
#include "ChannelStrip.h"
#include "XYPad.h"
#include "RecordingHealthBar.h"
#include "CommandPalette.h"
#include "KeyboardShortcutManager.h"
#include "QuickInspector.h"
#include "WorkflowPanels.h"

// Plugin-FX hosting: HostGraph discovers + instantiates plugins AND its processChain
// is now wired into processBlock for every deck, the mic bus, and the master (empty
// chains pass through). So loaded FX are audible — the UI is enabled. The curated
// "Sattari FX" loader lives in this panel (showSattariFxMenu).
#ifndef STEMDECK_ENABLE_PLUGIN_HOST
 #define STEMDECK_ENABLE_PLUGIN_HOST 1
#endif

struct StemDeckArrangementTestAccess;
class MobileArrangementView;

namespace stemdeck::share { struct Mix; }                                                       // SharePage.h
namespace stemdeck::offline { struct ExportControl; struct MixdownClip; struct MixdownRedrive; }   // ArrangementMixdownJob.h

class MainPluginEditor final : public juce::AudioProcessorEditor,
                               public juce::DragAndDropContainer,
                               public juce::DragAndDropTarget,
                               public juce::FileDragAndDropTarget,
                               private juce::Timer,
                               private juce::FileBrowserListener,
                               private juce::ListBoxModel,
                               private juce::AudioProcessorValueTreeState::Listener
{
public:
    explicit MainPluginEditor (MainPluginProcessor&);
    ~MainPluginEditor() override;

    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void resized() override;
    // Perform has two depths: the board (all channels) and one channel's own page.
    void showChannelBoard();
    void showArrangeDetail (bool detailed);
    void showChannelDetail (int channelIndex);   // a track opens the Blocks page, anything else its tools
    void showChannelTools (int channelIndex);    // the full control surface
    bool keyPressed (const juce::KeyPress&) override;

    // Select a deck's segmented tab (CUE/LOOP/FX/SYNC/SRC) from outside the editor.
    // Exists so StemDeckEditorRender can photograph every tab's panel — a tab whose
    // content is only reachable by clicking is a tab the PNG gate never checks.
    void selectDeckToolTab (int deckIndex, int tab);

    // Four workspaces are the product navigation. `files` remains available as a
    // command-palette utility; the legacy aliases keep render tools/source callers
    // compatible while making "performance" mean the actual Perform workspace.
    enum class PrimarySurface
    {
        perform, library, mixer, arranger, files, session,
        decks = perform,
        performance = perform
    };
    // Deterministic surface selection for render/interaction gates. This deliberately
    // uses the same callbacks as nav clicks, so tests cannot exercise a fake layout.
    void selectPrimarySurface (PrimarySurface surface);

    // Deterministic disclosure for the whole-window render gate. This is the same
    // state reached by clicking the Master Output card, without depending on a
    // hard-coded test coordinate.
    void setMasterDetailVisible (bool visible, bool showAdvanced = true);

private:
    friend class MobileArrangementView;
    friend struct StemDeckArrangementTestAccess;
    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;
    using ComboBoxAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;

    struct DeckControls
    {
        juce::TextButton load { "Load" };
        juce::ComboBox stemLane;
        juce::TextButton loadStem { "Stem" };
        juce::TextButton aiStems { "AI Split" };
        // Always-reachable controls for secondary/collapsed decks. Display order
        // matches the performance waveform: VOX / DRM / BAS / OTH.
        std::array<juce::TextButton, 4> compactStemButtons;
        juce::TextButton extractMidi;   // audio→MIDI melody extraction (SRC tab)
        juce::TextButton extractDrums;  // beatbox/percussion→drum pattern (SRC tab)
        juce::ToggleButton play;
        juce::TextButton cue { "Cue" };
        juce::ComboBox tempoInterpretation;
        juce::ComboBox syncMode;
        juce::ComboBox keyTarget;
        juce::ToggleButton keyLock;
        juce::ToggleButton liveKey;
        juce::Label keyInfo;
        juce::Label stemStatus;
        juce::Slider bpm, beatOffset, downbeat, volume, fader, pitch, low, mid, high, filter;
        std::array<stemdeck::StemGainKnob, DeckPlayer::numStemLanes> stemGains;   // 0/100/300 knobs (§3)
        std::unique_ptr<ButtonAttachment> playAttachment, keyLockAttachment, liveKeyAttachment;
        std::unique_ptr<ComboBoxAttachment> keyTargetAttachment, tempoInterpretationAttachment, syncModeAttachment;
        std::unique_ptr<SliderAttachment> bpmAttachment, beatOffsetAttachment, downbeatAttachment, volumeAttachment, faderAttachment, pitchAttachment, lowAttachment, midAttachment, highAttachment, filterAttachment;
        std::array<std::unique_ptr<SliderAttachment>, DeckPlayer::numStemLanes> stemGainAttachments;

        // ── Hot cues ──────────────────────────────────────────────────────────
        std::array<juce::TextButton, MainPluginProcessor::numHotCues> hotCues;

        // ── Loop controls ─────────────────────────────────────────────────────
        juce::TextButton loopIn   { "In" };
        juce::TextButton loopOut  { "Out" };
        juce::TextButton loopToggle { "Loop" };
        juce::TextButton loopHalf { "1/2" };
        juce::TextButton loopDouble { juce::String::fromUTF8 ("\xc3\x97" "2") };

        // ── Intro / Outro DJ markers ──────────────────────────────────────────
        juce::TextButton introEndBtn   { "Intro End" };
        juce::TextButton outroStartBtn { "Outro Start" };

        // ── Slip mode + Loop Roll ─────────────────────────────────────────────
        juce::TextButton slipButton    { "Slip" };
        juce::TextButton quantizeButton { "Q 1/4" };
        // Beat-size loop roll buttons: 1/4  1/2  1  2  4  8 beats
        std::array<juce::TextButton, 6> beatRollBtns;
        static constexpr std::array<double, 6> kBeatRollLengths { 0.25, 0.5, 1.0, 2.0, 4.0, 8.0 };
        static constexpr std::array<const char*, 6> kBeatRollLabels { "1/4","1/2","1","2","4","8" };
        bool loopRollActive = false;

        // ── Beat jump (back: bars[3]=32 [2]=16 [1]=8 [0]=4, fwd mirror) ──────
        std::array<juce::TextButton, 4> beatJumpBack;
        std::array<juce::TextButton, 4> beatJumpFwd;

        // ── Built-in FX ───────────────────────────────────────────────────────
        juce::Slider reverbMix, echoMix;
        std::unique_ptr<SliderAttachment> reverbMixAttachment, echoMixAttachment;
        // Superknob: drives reverb + echo simultaneously (not APVTS-attached)
        juce::Slider macroKnob;

        // ── Per-stem FX (drums/bass/music/vocals): filter + space/echo send ────
        std::array<juce::Slider, 4> stemFilt, stemSend, stemPitch;
        std::array<std::unique_ptr<SliderAttachment>, 4> stemFiltAttachments, stemSendAttachments, stemPitchAttachments;

        // ── Crossfader assign: A / Center / B ────────────────────────────────
        std::array<juce::TextButton, 3> cfSideBtns;   // [0]=A  [1]=Ctr  [2]=B

        // ── Toolbox tabs (declutter): CUE / LOOP / FX / SYNC / SRC ─────────────
        enum ToolTab { TabCue = 0, TabLoop, TabFx, TabSync, TabSrc, NumToolTabs };
        std::array<juce::TextButton, NumToolTabs> toolTabs;
        int activeToolTab = TabCue;
    };

    struct PadControls
    {
        juce::TextButton trigger;
        juce::TextButton load { "Load" };
        juce::Slider gain;
        std::unique_ptr<SliderAttachment> gainAttachment;
    };

    class ArrangementRecorderView final : public juce::Component,
                                          public juce::FileDragAndDropTarget,
                                          private juce::ChangeListener
    {
    public:
        // Performance channels occupy the first slots, while the arranger owns a
        // larger independent pool for post-performance audio and MIDI layers.
        // Keeping this bounded avoids audio-thread allocation while removing the
        // old eight-track editing ceiling.
        static constexpr int numPerformanceLanes = MainPluginProcessor::numDecks;
        static constexpr int numLanes = 16;
        static constexpr int masterLane = numLanes;
        static constexpr int numEditableLanes = numLanes + 1;
        // Pulsebox-style track headers: icon/identity, M/S/automation and a real
        // gain readout remain legible while the timeline scrolls independently.
        static constexpr int trackHeaderWidth = 200;

        enum class Mode { Idle, Recording, Finished };

        struct AutomationCurve
        {
            juce::String label;
            juce::Colour colour;
            float minValue = 0.0f, maxValue = 1.0f;
            std::vector<std::pair<double, float>> points;
        };

        using DeckAutomation = std::vector<AutomationCurve>;

        // Follow actions: what happens when a clip finishes in the clip launcher
        enum class FollowAction { None, Next, Prev, RandomOther, Stop };

        // Clip-launcher slot state (beat-quantized transitions)
        enum class SlotState { Idle, WaitingToStart, Running };

        // Overlap resolution when a clip is dragged/dropped onto existing clips
        enum class OverlapMode { Keep, Push, Replace };

        enum class TrackType { Performance, Audio, Midi, LiveInput, StemLayer,
                               Group, Return, MasterReference };

        struct TrackState
        {
            TrackType type = TrackType::Audio;
            juce::String name;
            juce::String inputRoute { "None" };
            juce::String outputRoute { "Master" };
            bool recordArmed = false;
            bool monitoring = false;
        };

        // A clip is a region [trimStartSeconds, trimEndSeconds] of its source file,
        // shown in place on the timeline (timeline position == source region). A
        // lane holds one or more clips; razor-splitting one produces two adjacent
        // clips referencing the same file.
        struct LaneClip
        {
            LaneClip() = default;
            LaneClip (juce::File sourceFile, double sourceDuration,
                      double trimStart, double trimEnd, double timelineStart,
                      double fadeIn, double fadeOut, bool isSelected,
                      juce::String displayLabel = {})
                : file (std::move (sourceFile)), durationSeconds (sourceDuration),
                  trimStartSeconds (trimStart), trimEndSeconds (trimEnd),
                  timelineStartSeconds (timelineStart), fadeInSeconds (fadeIn),
                  fadeOutSeconds (fadeOut), selected (isSelected),
                  label (std::move (displayLabel))
            {}

            juce::File file;
            double durationSeconds = 0.0;      // full source-file duration
            double trimStartSeconds = 0.0;     // source in-point
            double trimEndSeconds = 0.0;       // source out-point
            double timelineStartSeconds = 0.0; // free position on the timeline
            double fadeInSeconds = 0.0;
            double fadeOutSeconds = 0.0;
            bool selected = false;
            juce::String label;          // optional display name (overrides the filename)
            juce::uint32 colourArgb = 0; // 0 = use the lane colour; else an explicit clip colour

            // Clip launcher metadata
            FollowAction followAction  = FollowAction::None;
            float        followProbability = 1.0f;   // 0..1
            bool         locked        = false;      // prevent accidental drag
            int          sourceTake    = -1;         // >=0 when promoted from a take lane
            bool         active        = true;       // Ableton-style clip activation
            float        gainDb        = 0.0f;       // non-destructive region gain
            // Session loop region: seconds per loop cycle (0 = not a loop) and the
            // source span that was actually performed. Dragging the end past
            // loopRecordedEndSeconds repeats the final cycle (LoopExtension.h).
            double       loopPeriodSeconds       = 0.0;
            double       loopRecordedStartSeconds = 0.0;
            double       loopRecordedEndSeconds   = 0.0;
            // A printed stem (StemPrint.h): which stem, whose channel, and the level it
            // was performed at. File time is take time. Null for ordinary clips.
            std::shared_ptr<const stemdeck::stemprint::Region> performed;
            int          sourceChannel = -1;
            // Handovers moved since the take: from (or up to) `at` in file time, this
            // block's tone curves play `by` later. The level is already in `performed`.
            struct ToneShift { double at = 0.0, by = 0.0; bool after = true, movedEnd = false; };
            std::vector<ToneShift> toneShifts;
            bool canLoopExtend() const noexcept
            {
                return loopPeriodSeconds > 0.0
                    && loopRecordedEndSeconds - loopRecordedStartSeconds >= loopPeriodSeconds - 1.0e-6;
            }

            double lengthSeconds() const noexcept { return juce::jmax (0.0, trimEndSeconds - trimStartSeconds); }
            double timelineEndSeconds() const noexcept { return timelineStartSeconds + lengthSeconds(); }
        };

        using LaneClips = std::array<std::vector<LaneClip>, numEditableLanes>;

        // A per-lane MIDI clip: notes positioned (in beats) from its timeline start.
        struct MidiNote { int pitch = 60; double startBeats = 0.0; double lengthBeats = 1.0; int velocity = 100; int channel = 1, releaseVelocity = 0; };
        struct MidiClipData { bool active = false; double timelineStartSeconds = 0.0; std::vector<MidiNote> notes; std::vector<stemdeck::midi::Expression> expression; juce::File samplerFile; int rootNote = 60; bool oneShot = false; bool usePrintedAudio = false; MidiClipPlayer::LaneAutomation capturedAutomation; juce::File printedFile; };
        const MidiClipData* midiClipData(int lane,int index) const noexcept {return juce::isPositiveAndBelow(lane,numEditableLanes)&&juce::isPositiveAndBelow(index,(int)midiClips[(size_t)lane].size())?&midiClips[(size_t)lane][(size_t)index]:nullptr;}
        MidiClipPlayer::LaneAutomation midiLaneAutomation(int lane) const;
        void setMidiClipData(int lane,int index,MidiClipData data);
        bool activateMidiClip(int lane,int index); // Caller owns the undo snapshot.

        ArrangementRecorderView();
        ~ArrangementRecorderView() override;

        void initialise (juce::AudioFormatManager& formatManager, juce::AudioThumbnailCache& cache);
        void setIdle (juce::String hint);
        void setRecordingProgress (double elapsedSeconds, juce::String recordingPath);
        void setArrangement (const juce::File& masterFile,
                             const std::array<juce::File, numPerformanceLanes>& deckFiles,
                             juce::String statusLine);
        // Load the canonical arrangement produced at Stop, including its performed
        // clip regions, input lane, and captured automation. Returns false when the
        // document is missing or invalid so callers can fall back to raw WAV lanes.
        bool setArrangementFromCapture (const juce::File& arrangementFile,
                                        juce::String statusLine);
        void setDeckAutomation (
            std::array<DeckAutomation, numPerformanceLanes> automation);
        void clearArrangement();
        bool hasArrangement() const noexcept { return mode == Mode::Finished; }
        const LaneClips& getClips() const noexcept { return clips; }
        int getSelectedLane() const noexcept { return selectedLane; }

        // Total user-created/captured tracks (master reference excluded). Only a
        // page is drawn at once, so all sixteen remain usable on small screens.
        void setVisibleLanes (int n)
        {
            const int clamped = juce::jlimit (1, numLanes, n);
            if (clamped == visibleLanes) return;
            visibleLanes = clamped;
            firstVisibleLane = juce::jlimit (
                0, juce::jmax (0, visibleLanes - lanesPerPage), firstVisibleLane);
            for (int i = clamped; i < numLanes; ++i)
                laneRects[(size_t) i] = {};
            repaint();
        }
        int getVisibleLanes() const noexcept { return visibleLanes; }
        void ensureVisibleLanes (int n) { if (n > visibleLanes) setVisibleLanes (n); }
        int addTrack (TrackType type, juce::String name = {});
        bool removeTrack (int lane);
        bool importAudioFiles (int lane, const juce::StringArray& files,
                               double timelineSeconds);
        const TrackState& getTrackState (int lane) const noexcept;
        void setTrackName (int lane, juce::String name);
        void setTrackInputRoute (int lane, juce::String route);
        void setTrackOutputRoute (int lane, juce::String route);
        void setTrackRecordArmed (int lane, bool armed);
        void setTrackMonitoring (int lane, bool monitoring);
        int firstArmedMidiTrack() const noexcept;
        bool hasArmedTracks() const noexcept
        {
            for (int lane = 0; lane < visibleLanes; ++lane)
                if (trackStates[(size_t) lane].recordArmed) return true;
            return false;
        }
        static juce::String defaultTrackName (TrackType type, int ordinal);
        static juce::String trackTypeLabel (TrackType type);
        void updateClipAfterBounce (int laneIndex, const juce::File& newFile, double newDuration);
        // Write the repeats a loop region was dragged out to, and point the
        // region at the result. Returns false (region unchanged) on failure.
        bool materializeLoopExtension (int laneIndex, int clipIndex);
        void resetSelectedClipEdits();
        void resetClipEdits (int laneIndex);
        bool copyClip (int sourceLane, int destLane);
        void setSnap (bool enabled, double beatGrid, double bpm);
        void setPlaybackPosition (double seconds, bool active);
        void setRazorMode (bool shouldSplit);
        bool isRazorMode() const noexcept { return razorMode; }
        void splitClipAt (int laneIndex, int clipIndex, double timeSeconds);
        void deleteClip (int laneIndex, int clipIndex);
        void deleteSelectedClip();
        void duplicateClip (int laneIndex, int clipIndex);
        void duplicateSelectedClip();
        void toggleSelectedClipActive();
        void setClipActive (int laneIndex, int clipIndex, bool shouldBeActive);
        void setClipGainDb (int laneIndex, int clipIndex, float gainDb);
        void setClipLabel (int laneIndex, int clipIndex, const juce::String& label);
        void setClipColour (int laneIndex, int clipIndex, juce::uint32 argb);
        void setClipLocked (int laneIndex, int clipIndex, bool shouldLock);
        bool relinkClip (int laneIndex, int clipIndex, const juce::File& replacement);
        bool compClipFromTakeState (int laneIndex, int clipIndex, int takeIndex,
                                    const juce::ValueTree& takeState);
        void zoomIn();
        void zoomOut();
        void zoomToFit();
        void setFollowPlayback (bool shouldFollow) noexcept { followPlayback = shouldFollow; }
        bool isFollowingPlayback() const noexcept { return followPlayback; }
        void setAllAutomationVisible (bool shouldShow)
        {
            for (int i = 0; i < visibleLanes; ++i)
                editAuto[(size_t) i].visible = shouldShow;
            repaint();
        }
        bool hasVisibleAutomation() const noexcept
        {
            for (int i = 0; i < visibleLanes; ++i)
                if (editAuto[(size_t) i].visible)
                    return true;
            return false;
        }

        juce::ValueTree toState() const;                  // serialize clips + lane state + loop
        void fromState (const juce::ValueTree& state);

        // Undo / redo. Callers should snapshot via captureLaneState() before any edit,
        // then call commitEdit() after the edit completes to push it onto the stack.
        // A snapshot captures the whole lane (its full clip vector) so split / delete
        // round-trip cleanly.
        struct CapturedDspAutomation
        {
            std::vector<std::pair<double, float>> lowDb, midDb, highDb, filter,
                                                          reverbMix, echoMix;
            bool empty() const noexcept
            {
                return lowDb.empty() && midDb.empty()
                    && highDb.empty() && filter.empty()
                    && reverbMix.empty() && echoMix.empty();
            }
        };
        struct CapturedMasterAutomation
        {
            std::vector<std::pair<double, float>> gainDb, fxX, fxY,
                                                          smartAmount,
                                                          smartMode,
                                                          smartOn,
                                                          limiterCeilingDb,
                                                          tempoBpm,   // performed master tempo (tempo re-export)
                                                          clockBeat, clockBpm;   // where the beat was, and the tempo there (bar lines)
            bool empty() const noexcept
            {
                return gainDb.empty() && fxX.empty() && fxY.empty()
                    && smartAmount.empty() && smartMode.empty()
                    && smartOn.empty() && limiterCeilingDb.empty()
                    && tempoBpm.empty() && clockBeat.empty();
            }
        };
        struct LaneSnapshot
        {
            int lane = -1;
            std::vector<LaneClip> state;
            bool full = false;
            LaneClips allState;
            std::array<CapturedDspAutomation, numLanes> allCapturedDsp;
            CapturedMasterAutomation allCapturedMaster;
            std::array<std::vector<MidiClipData>, numEditableLanes> allMidi;
            // Mix, loop and complete editable automation state ride along so every
            // audible arranger edit—not only clip geometry—round-trips through undo.
            std::array<std::array<std::vector<std::pair<double, float>>, 7>, numLanes> allAutoPoints;
            std::array<bool, numLanes> allAutoVisible {};
            std::array<int, numLanes> allAutoTarget {};
            std::array<bool, numEditableLanes> allMuted {}, allSoloed {};
            std::array<float, numEditableLanes> allGainDb {};
            std::array<int, numEditableLanes> allPitch {};
            std::array<TrackState, numEditableLanes> allTracks {};
            int savedVisibleLanes = 1;
            Mode savedMode = Mode::Idle;
            double savedLoopStart = 0.0, savedLoopEnd = 0.0;
            bool savedLoopEnabled = false;
        };
        // ---- Blocks (MainPluginEditor_ArrangementStems.cpp) ----
        // Every curve one clip plays through, in engine units and timeline seconds.
        // Playback and export both build from this, so they cannot disagree.
        struct ClipAutomation { stemdeck::stemprint::Curve gain, low, mid, high, filter, reverb, echo; };
        ClipAutomation automationForClip (int lane, const LaneClip&) const;
        // Replace captured channel clips with one row per stem. Undoable; the channel
        // clips stay in the project, switched off. False when no four rows are free.
        bool applyStemPrints (const std::vector<stemdeck::stemprint::Channel>&);
        bool hasStemBlocks() const noexcept;
        bool isAsCaptured() const noexcept { return asCaptured; }
        juce::File getTakeMaster() const { return masterFile; }
        double contentSeconds() const;
        // Peaks (0..1) of what a clip plays across its length, level included.
        std::vector<float> clipPeaks (int lane, int clip, int count) const;
        float laneVolumeAt (int lane, double seconds) const;      // the lane's volume curve, linear; 1 with none
        bool clipIsTurnedDown (int lane, int clip) const;         // that curve is at zero for the whole clip
        // Every clip on the lane has been read through and is silence (below -80 dB).
        // Reads the files off the message thread; false until it knows.
        bool isSilent (int lane) const;
        // Timeline limits a clip's edge can be pulled to.
        juce::Range<double> edgeLimits (int lane, int clip, bool endEdge) const;
        // The block this one hands over to: the next one in the row, starting around
        // where this one ends. -1 = none.
        int handoverPartner (int lane, int clip) const;
        // Move an edge. With `together`, the partner's start moves by the same amount, so
        // a transition is retimed as one thing. Returns the distance actually moved.
        double moveEdge (int lane, int clip, bool endEdge, double delta, bool together);
        void setEndFade (int lane, int clip, double seconds);      // 0 = a clean cut
        double endFadeSeconds (int lane, int clip) const;
        bool handOverAt (int lane, int clip, double timelineSeconds);
        LaneSnapshot captureLaneState (int laneIndex) const;
        LaneSnapshot captureFullState() const;   // whole arrangement (for cross-lane moves)
        // `label` names the edit for Undo: what was done, in a few words.
        void commitEdit (LaneSnapshot before, const juce::String& label = "Arrangement edit");
        bool canUndo() const noexcept { return ! undoStack.empty(); }
        bool canRedo() const noexcept { return ! redoStack.empty(); }
        void undo();
        void redo();
        void restoreSnapshot (const LaneSnapshot&);          // no undo step of its own
        // The app-wide history (MainPluginEditor_Undo.cpp) keeps the order of edits. It
        // hears of every edit here, and Undo on this view asks it first. Unset on the
        // phone, where undo() and redo() stand alone.
        std::function<void (const juce::String& label)> onEditCommitted;
        std::function<void()> onHistoryCleared;
        std::function<void (bool redo)> onUndoRequest;
        std::function<juce::String (bool redo)> undoStepName;   // empty: nothing to undo
        struct UndoStacks { std::vector<LaneSnapshot> undo, redo; };
        UndoStacks takeUndoStacks() { return { std::exchange (undoStack, {}), std::exchange (redoStack, {}) }; }
        void setUndoStacks (UndoStacks s) { undoStack = std::move (s.undo); redoStack = std::move (s.redo); }
        void clearRedo() { redoStack.clear(); }
        int undoDepth() const noexcept { return (int) undoStack.size(); }
        void dropOldestUndo (int n) { undoStack.erase (undoStack.begin(), undoStack.begin() + juce::jlimit (0, (int) undoStack.size(), n)); }
        void reloadClipThumbs();

        // ---- Handovers (MainPluginEditor_ArrangementStems.cpp) ----
        // One channel giving way to the next, over every stem: the edges of both songs'
        // blocks that fall inside it. Moving it moves all of them by the same amount.
        struct Handover
        {
            struct Edge { int lane = -1, clip = -1; bool start = false, end = false, outgoing = false; };
            int from = -1, to = -1;                  // channels
            double start = 0.0, end = 0.0;           // timeline
            std::vector<Edge> edges;
        };
        std::vector<Handover> handovers() const;
        struct HandoverLimits { double earliest = 0.0, latest = 0.0; juce::String early, late; };   // why it stops there
        // `slide`: the incoming song, and the mix after it, move along in time. Without it
        // both songs stay where they are and only the handover moves across them.
        HandoverLimits handoverLimits (const Handover&, bool slide) const;
        void moveHandover (const Handover&, double by, bool slide);
        // The songs on the stem rows: one play of one track on one channel.
        struct SongPass { int channel = -1; juce::String title; double start = 0.0, end = 0.0, from = 0.0, until = 0.0, shift = 0.0;
                          std::vector<std::pair<int, int>> clips; };
        std::vector<SongPass> songPasses() const;
        stemdeck::blocks::BarGrid barGrid (double fallbackBpm) const;
        juce::String barGridKey (double fallbackBpm) const;   // changes when barGrid() would
        void runInBackground (std::unique_ptr<juce::ThreadPoolJob>) const;

        std::function<void(int)> onClearDeckRequest;
        std::function<void(int)> onStopDeckRequest;   // stop the deck's transport (launcher Stop)
        std::function<void(int)> onRouteRequest;
        std::function<void(int)> onTrackStateChanged;
        std::function<void()>    onThumbnailsChanged;   // more waveform data arrived
        std::function<void()>    onLaneMixChanged;    // mute/solo/gain edited — apply live
        std::function<void(double)> onSeek;   // user clicked the ruler to move the play cursor
        struct MidiRef { int lane = -1; int clip = -1; bool valid() const noexcept { return lane >= 0 && clip >= 0; } };
        std::function<void(int,int)> onEditMidiClip;   // (lane, clip) double-clicked

        // ---- Per-lane MIDI clips (multiple per lane, draggable) ----
        int    numMidiClips (int lane) const noexcept { return juce::isPositiveAndBelow (lane, numEditableLanes) ? (int) midiClips[(size_t) lane].size() : 0; }
        double midiClipStart (int lane, int idx) const noexcept;
        const std::vector<MidiNote>& midiClipNotes (int lane, int idx) const;
        int    addMidiClip (int lane, double timeSec);
        void   setMidiClipNotes (int lane, int idx, std::vector<MidiNote> notes);
        MidiRef midiClipAt (juce::Point<int> p) const;
        std::function<void(double,double,bool)> onLoopChanged;   // loop region changed (start, end, enabled)
        void setLoopEnabled (bool shouldLoop);
        bool isLoopEnabled() const noexcept { return loopEnabled; }

        // Clip launcher (beat-quantized slot triggers)
        void triggerSlot (int lane, int clip) noexcept;
        void triggerAllSlots() noexcept;    // queues clip[0] of every occupied deck lane
        void setSlotState (int lane, SlotState state) noexcept;
        SlotState getSlotState (int lane) const noexcept;
        int getLauncherClip (int lane) const noexcept;

        // Callback: editor hooks this to show the follow-action popup menu
        std::function<void(int lane, int clip)> onFollowActionRequest;
        std::function<juce::StringArray()> onGetCompTakeNames;
        std::function<bool(int lane, int clip, int take)> onCompFromTakeRequest;

        // Overlap resolution mode (public accessor for the editor toolbar button)
        OverlapMode getOverlapMode() const noexcept { return overlapMode; }
        void setOverlapMode (OverlapMode m) noexcept { overlapMode = m; }

        // Per-lane mute/solo/volume (applied when the arrangement playback schedule is built).
        bool laneAudible (int lane) const noexcept
        {
            if (! juce::isPositiveAndBelow (lane, numEditableLanes)) return true;
            bool anySolo = false;
            for (int i = 0; i < numLanes; ++i) anySolo = anySolo || laneSoloed[(size_t) i];
            return ! laneMuted[(size_t) lane] && (! anySolo || laneSoloed[(size_t) lane]);
        }
        float laneGainLinear (int lane) const noexcept
        {
            return juce::isPositiveAndBelow (lane, numEditableLanes)
                       ? juce::Decibels::decibelsToGain (laneGainDb[(size_t) lane]) : 1.0f;
        }
        float getLaneGainDb (int lane) const noexcept { return juce::isPositiveAndBelow (lane, numEditableLanes) ? laneGainDb[(size_t) lane] : 0.0f; }
        int getLanePitch (int lane) const noexcept { return juce::isPositiveAndBelow (lane, numEditableLanes) ? lanePitch[(size_t) lane] : 0; }
        // A stem block's print rendered again at the row's pitch, beside the print.
        static juce::File pitchedFile (const juce::File& print, int semitones)
        {
            return semitones == 0 ? print
                 : print.getSiblingFile (print.getFileNameWithoutExtension() + (semitones > 0 ? ".up" : ".down")
                                         + juce::String (std::abs (semitones)) + "st.flac");
        }
        // The file a clip plays: its pitched render once it exists, else the clip's own.
        juce::File playedFile (int lane, const LaneClip& c) const
        {
            const int st = getLanePitch (lane);
            if (st == 0 || c.performed == nullptr) return c.file;
            const auto f = pitchedFile (c.file, st);
            return f.existsAsFile() ? f : c.file;
        }
        void  setLaneGainDb (int lane, float db)
        {
            if (! juce::isPositiveAndBelow (lane, numEditableLanes)) return;
            const float clamped = juce::jlimit (stemdeck::gainscale::kMinDb,
                                                stemdeck::gainscale::kMaxDb, db);
            if (std::abs (laneGainDb[(size_t) lane] - clamped) < 1.0e-6f) return;
            auto before = captureFullState();
            laneGainDb[(size_t) lane] = clamped;
            commitEdit (std::move (before), "Row level");
            if (onLaneMixChanged) onLaneMixChanged();
            repaint();
        }
        // ---- Editable automation: sample-accurate lane volume ----
        // v3 captures use a pre-fader/pre-insert source, so the performed trim/fader
        // curve is promoted here and can be perfected without double-processing.
        // Additional EQ/filter/insert automation will use the same render graph.
        enum AutoTarget { volumeAuto, lowAuto, midAuto, highAuto,
                          filterAuto, reverbAuto, echoAuto, numAutoTargets };
        struct EditAutomation
        {
            bool visible = false;
            int  target  = 0;
            // Curves are stored normalized so every target shares one predictable
            // editor gesture. They are converted to engine units at playback time.
            std::array<std::vector<std::pair<double, float>>, numAutoTargets> curves;
            const auto& pointsForTarget (int index) const noexcept
            {
                return curves[(size_t) juce::jlimit (0, numAutoTargets - 1, index)];
            }
            auto& pointsForTarget (int index) noexcept
            {
                return curves[(size_t) juce::jlimit (0, numAutoTargets - 1, index)];
            }
            bool empty() const noexcept
            {
                for (const auto& curve : curves) if (! curve.empty()) return false;
                return true;
            }
        };
        void  setShowDemoBlocks (bool on) { showDemoBlocks = on; repaint(); }   // showcase placeholder clips
        bool  isAutomationVisible (int lane) const noexcept { return juce::isPositiveAndBelow (lane, numLanes) && editAuto[(size_t) lane].visible; }
        // Interpolated value at a play position; returns -1 when the lane's curve
        // is hidden or empty. targetOut receives the curve's parameter target.
        float automationValueAt (int lane, double seconds, int& targetOut) const;
        const EditAutomation* editAutomationForLane (int lane) const noexcept
        {
            return juce::isPositiveAndBelow (lane, numLanes)
                       ? &editAuto[(size_t) lane] : nullptr;
        }
        const CapturedDspAutomation* capturedDspForLane (
            int lane) const noexcept
        {
            return juce::isPositiveAndBelow (lane, numLanes)
                       ? &capturedDsp[(size_t) lane] : nullptr;
        }
        // Tempo the loaded take was performed at (0 = unknown: a take written
        // before this was recorded). Drives tempo re-export.
        double performedBpm() const noexcept { return takePerformedBpm; }
        bool performedTempoVaried() const noexcept { return takeTempoVaried; }
        const CapturedMasterAutomation& capturedMasterAutomation() const noexcept
        {
            return capturedMaster;
        }

        bool  isLaneMuted  (int lane) const noexcept { return juce::isPositiveAndBelow (lane, numEditableLanes) && laneMuted[(size_t) lane]; }
        bool  isLaneSoloed (int lane) const noexcept { return juce::isPositiveAndBelow (lane, numEditableLanes) && laneSoloed[(size_t) lane]; }
        void  toggleLaneMute (int lane)
        {
            if (! juce::isPositiveAndBelow (lane, numEditableLanes)) return;
            auto before = captureFullState();
            laneMuted[(size_t) lane] = ! laneMuted[(size_t) lane];
            commitEdit (std::move (before), laneMuted[(size_t) lane] ? "Silence row" : "Bring row back");
            if (onLaneMixChanged) onLaneMixChanged();
            repaint();
        }
        void  toggleLaneSolo (int lane)
        {
            if (! juce::isPositiveAndBelow (lane, numEditableLanes)) return;
            auto before = captureFullState();
            laneSoloed[(size_t) lane] = ! laneSoloed[(size_t) lane];
            commitEdit (std::move (before), laneSoloed[(size_t) lane] ? "Solo row" : "Solo off");
            if (onLaneMixChanged) onLaneMixChanged();
            repaint();
        }

        void paint (juce::Graphics&) override;
        void resized() override;
        void mouseMove (const juce::MouseEvent& e) override;
        void mouseDown (const juce::MouseEvent& e) override;
        void mouseDrag (const juce::MouseEvent& e) override;
        void mouseUp (const juce::MouseEvent& e) override;
        void mouseDoubleClick (const juce::MouseEvent& e) override;
        void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

        // Free audio import: drag an audio file onto a lane to place a clip.
        bool isInterestedInFileDrag (const juce::StringArray& files) override;
        void fileDragEnter (const juce::StringArray& files, int x, int y) override;
        void fileDragMove  (const juce::StringArray& files, int x, int y) override;
        void fileDragExit  (const juce::StringArray& files) override;
        void filesDropped  (const juce::StringArray& files, int x, int y) override;

    private:
        friend class ::MobileArrangementView;
        friend struct ::StemDeckArrangementTestAccess;
        void changeListenerCallback (juce::ChangeBroadcaster*) override;
        void loadThumbnail (juce::AudioThumbnail& thumb, const juce::File& file);
        double computeMaxLengthSeconds() const;
        void drawCurve (juce::Graphics& g, juce::Rectangle<int> bounds,
                        const AutomationCurve& curve, double timeScale) const;

        // ---- Layout and paint (MainPluginEditor_ArrangementPaint.cpp) ----
        // layoutTimeline() computes every rectangle, including every hit target,
        // from current state. It runs from resized() and at the top of paint();
        // the paint* helpers only draw. Hit targets used to be assigned while
        // drawing, so a click after a resize used the previous frame's geometry,
        // and lanes paged off-screen kept live button rectangles over the
        // lanes that replaced them.
        struct TimelineLayout
        {
            juce::Rectangle<int> header, statusArea, scrollStrip, ruler, rulerLabel, masterLaneRect;
            juce::Rectangle<int> mapRect;
            int gridLeft = 0, gridRight = 0, gridTop = 0, gridBottom = 0;
            int laneHeight = 0, shownTracks = 0;
            double maxLen = 0.0, bpm = 120.0, secsPerBeat = 0.5, secsPerBar = 2.0, rulerLen = 0.0;
            int firstVisibleBar = 0, lastVisibleBar = 0, labelStep = 1;
        };
        struct LaneHeaderGeometry
        {
            juce::Rectangle<int> cell, numberBox, titleBox, typeBox, controls;
            juce::Rectangle<int> mute, solo, automation, armSlot, monitorSlot, route;
            juce::Rectangle<int> gainTrack, gainValue;
            bool hasMixControls = false, recordable = false, monitorable = false;
        };
        struct InspectorGeometry
        {
            juce::Rectangle<int> mixTab, fxTab, body;              // body: what is left below the fixed rows
            juce::Rectangle<int> channelHead;                      // valid lane only
            juce::Rectangle<int> mute, solo, automation;           // MIX page only
            juce::Rectangle<int> mixTitle, faderArea, gainTrack, readout;
        };
        TimelineLayout timeline;
        void layoutTimeline();
        LaneHeaderGeometry laneHeaderGeometry (int lane, juce::Rectangle<int> laneRect) const;
        InspectorGeometry inspectorGeometry() const;
        static juce::Rectangle<int> laneTrackRect (juce::Rectangle<int> laneRect) noexcept
        {
            return laneRect.withTrimmedLeft (trackHeaderWidth).reduced (4, 3);
        }
        static juce::Rectangle<int> autoTargetChipRect (juce::Rectangle<int> track) noexcept
        {
            return { track.getRight() - 62, track.getY() + 2, 60, 15 };
        }

        void paintToolRail (juce::Graphics&) const;
        void paintHeaderRow (juce::Graphics&) const;
        void paintRuler (juce::Graphics&) const;
        void paintLane (juce::Graphics&, int lane, juce::Rectangle<int> laneRect,
                        const juce::String& laneTitle, juce::Colour colour) const;
        void paintLaneHeader (juce::Graphics&, int lane, juce::Rectangle<int> laneRect,
                              const juce::String& laneTitle, juce::Colour colour) const;
        void paintLaneGrid (juce::Graphics&, juce::Rectangle<int> track) const;
        void paintDemoBlock (juce::Graphics&, int lane, juce::Rectangle<int> track, juce::Colour colour) const;
        void paintAudioClips (juce::Graphics&, int lane, juce::Rectangle<int> track,
                              juce::Colour colour, bool laneSelected) const;
        juce::Rectangle<int> paintAudioClip (juce::Graphics&, int lane, int clipIndex,
                                             juce::Rectangle<int> track, juce::Colour laneColour,
                                             bool laneSelected) const;
        void paintRecordingLane (juce::Graphics&, juce::Rectangle<int> track, juce::Colour colour) const;
        void paintEmptyLaneHint (juce::Graphics&, int lane, juce::Rectangle<int> track) const;
        void paintMidiClips (juce::Graphics&, int lane, juce::Rectangle<int> track, juce::Colour colour) const;
        void paintAutomationEditor (juce::Graphics&, int lane, juce::Rectangle<int> track) const;
        void paintDetailPanel (juce::Graphics&) const;
        void paintInspector (juce::Graphics&) const;
        void paintInspectorMixPage (juce::Graphics&, const InspectorGeometry&, juce::Colour channelColour) const;
        void paintInspectorFxPage (juce::Graphics&, juce::Rectangle<int> panel, juce::Colour channelColour) const;
        void paintLauncherSlotStates (juce::Graphics&) const;
        void paintTimelineOverlays (juce::Graphics&) const;   // drag target, loop, playhead
        void paintScrollbar (juce::Graphics&) const;
        void paintStatusBar (juce::Graphics&) const;

        Mode mode = Mode::Idle;
        juce::String status { "Hit Record to capture your set as editable channels." };
        double elapsedSeconds = 0.0;
        juce::String recordingPath;

        juce::AudioFormatManager* formatManager = nullptr;
        juce::AudioThumbnailCache* thumbnailCache = nullptr;
        std::unique_ptr<juce::AudioThumbnail> masterThumb;
        std::array<std::unique_ptr<juce::AudioThumbnail>, numLanes> deckThumbs;
        std::array<juce::String, numLanes> laneDisplayNames;
        std::map<juce::String, std::unique_ptr<juce::AudioThumbnail>> clipThumbs;   // per imported file
        juce::AudioThumbnail* thumbForClip (int laneIndex, const LaneClip& clip) const;
        void ensureClipThumb (const juce::File& file);
        int laneAtY (int y) const;
        int  fileDragLane = -1;   // lane currently under a file drag (for highlight)
        std::array<bool, numEditableLanes> laneMuted {}, laneSoloed {};
        std::array<float, numEditableLanes> laneGainDb {};   // 0 dB default
        std::array<int, numEditableLanes> lanePitch {};      // semitones; a stem row plays a re-render (MainPluginEditor_RowPitch.cpp)
        std::array<TrackState, numEditableLanes> trackStates {};
        std::array<juce::Rectangle<int>, numEditableLanes> muteBtnRects {}, soloBtnRects {},
                                                               armBtnRects {}, monitorBtnRects {},
                                                               routeBtnRects {}, gainSliderRects {};
        std::array<juce::Rectangle<int>, numLanes> autoBtnRects {}, autoTargetRects {};
        std::array<EditAutomation, numLanes> editAuto;
        std::array<CapturedDspAutomation, numLanes> capturedDsp;
        CapturedMasterAutomation capturedMaster;
        double takePerformedBpm = 0.0;
        bool takeTempoVaried = false;
        mutable std::map<juce::String, std::shared_ptr<std::atomic<int>>> silence;   // -1 reading, 0 sound, 1 silent
        mutable std::unique_ptr<juce::ThreadPool> silencePool;
        bool asCaptured = false;       // nothing edited since the take was loaded
        int dragAutoLane = -1, dragAutoPointIdx = -1;
        int dragGainLane = -1;
        bool showDemoBlocks = false;   // showcase placeholder timeline clips (opt-in via Settings)
        std::array<std::vector<MidiClipData>, numEditableLanes> midiClips {};
        MidiRef activeMidiDrag;
        double  dragStartMidiStart = 0.0;
        juce::File masterFile;
        std::array<juce::File, numLanes> deckFiles {};
        LaneClips clips {};
        std::array<juce::Rectangle<int>, numEditableLanes> laneRects {};
        std::array<DeckAutomation, numLanes> deckAutomation;
        int visibleLanes = 1;   // grows to the real channel/track count
        int firstVisibleLane = 0;   // index into shownLanes, not a lane number
        int lanesPerPage = numLanes;
        // The lanes drawn, in order. Lanes with nothing on them (no clips, or only silent
        // ones; not armed, selected or showing automation) fold under one "+ N empty
        // tracks" row once anything is recorded, so a take reads first. Display only:
        // lane numbers, state and hit targets (laneRects) are unchanged.
        std::vector<int> shownLanes;
        int foldedLanes = 0;
        bool showEmptyLanes = false;
        juce::Rectangle<int> moreLanesRect;
        void refreshShownLanes();
        int selectedLane = -1;
        int selectedClip = -1;
        bool razorMode = false;
        juce::Point<int> lastContextPos;

        enum class Handle { None, Body, TrimStart, TrimEnd, FadeIn, FadeOut };
        struct HitTest { int lane = -1; int clip = -1; Handle handle = Handle::None; };
        HitTest hitTestAt (juce::Point<int> p) const;
        double timeAtX (int laneIndex, int x) const;
        HitTest activeDrag;
        int dragOrigLane = -1;   // lane a Body-drag started in (for cross-lane move detection)
        double dragStartValue = 0.0;
        juce::Point<int> dragStartPoint;
        juce::String dragReadout;
        LaneSnapshot pendingEditSnapshot;
        juce::MouseCursor cursorForHandle (Handle h) const;
        double snapTime (double seconds) const;
        juce::AudioThumbnail* thumbForLane (int laneIndex) const;

        bool snapEnabled = false;
        double snapBeatGrid = 0.25;
        double snapBpm = 120.0;
        double playbackPositionSeconds = -1.0;
        bool   playbackActive = false;
        bool   followPlayback = true;
        double cursorSeconds = 0.0;                       // play-start cursor (shown when stopped)
        juce::Rectangle<int> rulerBounds, timelineMapRect;   // computed in paint(), for click-to-seek
        double loopStartSeconds = 0.0, loopEndSeconds = 0.0;
        bool   loopEnabled = false;
        bool   rulerDragActive = false;
        double loopAnchorSeconds = 0.0;
        int    rulerDownX = 0;

        // ---- Timeline viewport: zoom + horizontal scroll ----
        double zoom = 1.0;                 // 1 = whole arrangement fits the width
        double viewStartSeconds = 0.0;     // left edge of the visible window
        juce::Rectangle<int> scrollTrackBounds, scrollThumbBounds, detailPanelBounds;   // computed in paint()
        // Pulsebox-inspired workspace chrome, implemented against real arranger
        // state: edit tools at left and a selected-channel Mix/FX inspector at right.
        juce::Rectangle<int> toolRailBounds, inspectorBounds;
        std::array<juce::Rectangle<int>, 5> toolRailButtonRects {};
        juce::Rectangle<int> inspectorMixTabRect, inspectorFxTabRect;
        juce::Rectangle<int> inspectorMuteRect, inspectorSoloRect,
                             inspectorAutomationRect, inspectorGainTrackRect;
        bool inspectorShowsFx = false;
        bool draggingInspectorGain = false;
        bool   draggingScrollBar = false;
        double scrollDragAnchorView = 0.0;
        int    scrollDragAnchorX = 0;
        double timelineContentSeconds() const;
        double visibleSeconds() const;
        void   clampView();
        void   setZoomAnchored (double newZoom, double anchorTime);
        int    timeToXIn (juce::Rectangle<int> track, double t) const;
        double xToTimeIn (juce::Rectangle<int> track, int x) const;

        std::vector<LaneSnapshot> undoStack;
        std::vector<LaneSnapshot> redoStack;
        void stepHistory (std::vector<LaneSnapshot>& from, std::vector<LaneSnapshot>& to);

        // ---- Clip launcher state (beat-quantized transitions) ----
        std::array<SlotState, numEditableLanes> slotStates {};
        std::array<int, numLanes> launcherClipPerLane {};   // per-lane queued clip index (-1 = none)

        // ---- Overlap resolution mode ----
        OverlapMode overlapMode = OverlapMode::Keep;

        // Apply overlap resolution when a clip is placed at a given position on a lane.
        // Returns true if the operation changed surrounding clips (for undo).
        void applyOverlapResolution (int laneIndex, const LaneClip& incoming);
    };

    MainPluginProcessor& processorRef;

    // Shared suite UI + cross-plugin preset system.
    StemDeckLookAndFeel lookAndFeel { stemdeck::tokens::selected };
    juce::SharedResourcePointer<stemdeck::BlocksMenuLook> menuLook;
    stemdeck::KeyboardShortcutManager keyboardShortcuts;
    sattari::presets::SattariPresetManager presetManager;
    juce::ComboBox userPresets;
    juce::TextButton savePresetButton { "Save Preset" };

    juce::AudioFormatManager thumbnailFormatManager;
    juce::AudioThumbnailCache thumbnailCache { 16 };

    juce::Label title, subtitle, tempoLabel, standaloneWorkflowGuide, pluginHostStatus;
    juce::Label liveMixerLabel, arrangementLabel, samplerLabel;
    juce::TextButton scanPluginsButton { "Scan FX" };
    juce::TextButton reloadPluginCacheButton { "Reload Cache" };
    juce::TextButton loadPluginButton { "Load FX" };
    juce::TextButton clearChainButton { "Clear FX" };
    juce::TextButton sattariFxButton { "Sattari FX" };   // curated one-click Sattari-suite loader
    stemdeck::SattariFxRack fxRack;                       // FX-rack panel (replaced the crossfader)
    juce::OwnedArray<stemdeck::PluginEditorWindow> pluginWindows;
    void addSattariFxToChain (int chainIndex);           // menu -> load into a specific chain
    bool pluginScanInFlight = false;
    void openChainPluginEditor (int chainIndex, int pluginIndex);
    // Plugin editors hold a raw reference to a processor OWNED BY THE GRAPH. Removing
    // or clearing a chain destroys that processor, so every open editor must be closed
    // FIRST or its next paint is a use-after-free.
    void closeAllPluginWindows() { pluginWindows.clear(); }
    juce::ComboBox pluginChainSelector, pluginSelector;
    juce::Label pluginHostMessage;
    juce::Array<juce::PluginDescription> knownHostPlugins;
    std::array<std::unique_ptr<WaveformDisplay>, MainPluginProcessor::numDecks> deckWaves;
    // Two-zone waveform (§2), shown for loaded decks in place of the flat WaveformDisplay.
    std::array<std::unique_ptr<stemdeck::WaveformRegion>, MainPluginProcessor::numDecks> deckWaveRegions;
    std::array<int, MainPluginProcessor::numDecks> waveDataState { { -1, -1, -1, -1 } };   // reload peaks on change
    void refreshDeckWaveData (int deckIndex);   // async peak extraction -> region
    static std::vector<float> extractPeaks (const juce::AudioBuffer<float>& buf, int bins);
    std::array<DeckControls, MainPluginProcessor::numDecks> deckControls;

    // ── Per-deck control strips (Row 1 always visible + Row 2 drawer) ────────────
    // Stacked full-width beneath the deck row. Wire live state each tick.
    std::array<std::unique_ptr<stemdeck::DeckStrip>, MainPluginProcessor::numDecks> deckStrips;
    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckStripBounds {};
    std::array<int,    MainPluginProcessor::numDecks> stripJumpBars  { { 4, 4, 4, 4 } };
    std::array<double, MainPluginProcessor::numDecks> stripLoopBeats { { 4.0, 4.0, 4.0, 4.0 } };
    std::array<int,    MainPluginProcessor::numDecks> stripQuant     { { 3, 3, 3, 3 } };
    std::array<bool,   MainPluginProcessor::numDecks> stripCueHeld   { {} };
    void configureDeckStrip (int deckIndex);
    void refreshDeckStrips();
    bool deckHasContent (int deckIndex) const;   // has a loaded track (or showcase title)
    // Hero / standard / recessed rendering weight for a channel's ~40 controls.
    // Rendering only — hit targets and behaviour are unchanged.
    void applyDeckControlWeights (int deckIndex);

    // ── Focus model: one musical source comes forward, peers become compact ──
    int  focusedDeck = 0;
    int  focusedChannelIndex = 0;
    void setFocusedDeck (int deckIndex);
    void setFocusedChannel (int channelIndex);
    void cycleFocusedSource (int direction);
    void toggleFocusedSourcePlayback();
    bool isDeckPresented (int deckIndex) const;
    int  firstHiddenEmptyDeck() const;
    void layoutCollapsedDeck (int deckIndex, juce::Rectangle<int> strip);
    void setDeckDetailVisible (int deckIndex, bool visible);
    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckCollapsedBounds {};
    std::array<int, MainPluginProcessor::numDecks> deckDimState { { -1, -1, -1, -1 } };
    // Width animation applies to every live channel, not only the four track
    // decks. Sessions may contain additional mic/line and instrument channels.
    std::array<float, kMaxChannels> deckWidthCurrent {};
    std::array<float, kMaxChannels> deckWidthTarget {};
    // The engine retains four empty compatibility slots, but they are not musical
    // sources until the user adds or drops content into one. This presentation-only
    // state gives a new project the requested empty canvas without changing session
    // or DSP topology.
    std::array<bool, MainPluginProcessor::numDecks> revealedEmptyDecks {};
    juce::Rectangle<int> emptySessionBounds {};
    juce::Rectangle<int> contextualInspectorBounds {};
    bool masterFocused = false;

    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckPanelBounds {};
    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckHeaderBounds {};
    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckStemBounds {};
    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckStemFxBounds {};
    // Segmented-control track and the well the active tab's panel sits in — painted
    // in paint() so the tabs read as one control over a recess (reference §3).
    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckTabStripBounds {};
    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckTabPanelBounds {};
    // Master Control Band — stage controls remain visible without displacing FX.
    void hideStageDock();
    bool wantsMasterPage() const;
    bool wantsToolsPage() const;
    void layoutMasterPages();
    void refreshMasterPages();
    void shareDeviceDelay();        // tells the processor how late the sound card plays (tempo link)
    void wireMasterPages();
    bool wantsTrackTools() const;
    void layoutTrackTools();
    void refreshTrackTools();
    void wireTrackTools();
    // Inputs and MIDI instruments: the Blocks page "More" opens for them.
    bool wantsSourcePage() const;
    void layoutSourcePage();
    void refreshSourcePage();
    void wireSourcePage();
    void runTool (stemdeck::blocks::BlocksToolsView::Tool);
    juce::Component& anchorFor (juce::Component& usual);   // where a menu opens from
    std::array<float, 2> masterMeterHold { { 0.0f, 0.0f } };   // per-channel peak-hold (0..1)
    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckMeterBounds {};  // console per-deck meters
    std::array<stemdeck::StemGainKnob, 4> masterStemGains;
    std::array<juce::TextButton, 4> masterStemMutes;
    std::array<juce::TextButton, 4> masterStemSolos;
    juce::TextButton keyLockAllButton { "Key Lock" };
    juce::TextButton aiMasterButton { "Auto master" };
    juce::ComboBox aiMasterMode;
    juce::Slider aiMasterAmount;   // depth of the auto-master (smartMasterAmount), was hardwired 0.8
    juce::TextButton rbxExportButton { "Export XML" };
    juce::TextButton rbxImportButton { "Import library" };
    std::unique_ptr<juce::FileChooser> rbxChooser;
    RekordboxIO::CueMap importedCues;   // path → cues, persisted; applied on deck load
    std::array<juce::String, MainPluginProcessor::numDecks> lastCuePaths;
    void applyImportedCues (int deckIndex);
    // From the Library's song details. pad -1: the first free one, or ask.
    void putSavedCueOnPad (const juce::File& song, const stemdeck::djimport::Cue&, int pad = -1);
    void useSavedLoop (const juce::File& song, const stemdeck::djimport::Loop&);
    // rekordbox .xml, Traktor .nml or a _Serato_ folder: crates into the library,
    // hot cues into the cue store. Returns the status line it showed.
    juce::String importDjLibrary (const juce::File& chosen);
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> aiMasterAttachment;
    std::unique_ptr<SliderAttachment> aiMasterAmountAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> aiMasterModeAttachment;
    juce::Rectangle<int> headerBarBounds {};
    juce::Rectangle<int> tempoChipBounds {};
    juce::Rectangle<int> projectToolbarBounds {};
    juce::Rectangle<int> projectToolbarLabelBounds {};
    juce::Rectangle<int> projectTempoLabelBounds {};
    juce::Rectangle<int> projectKeyLabelBounds {};
    juce::Rectangle<int> projectToolbarStatusBounds {};
    MixerSection mixerPanel;
    XYPad masterFxPad;
    juce::Slider crossfader, masterBpm, master, masterFilter, limiter, micGain;
    juce::ComboBox transitionFrom, transitionTo;
    juce::ComboBox crossfaderCurve;                 // Smooth / Linear / Sharp / Reverse
    juce::TextButton crossfaderCenter { "Center" };
    juce::TextButton crossfaderReverse { "Reverse" };   // hamster / reverse toggle
    juce::ToggleButton hostSync, beatSync, micMonitor, liveMidiButton;
    juce::TextButton tapTempoButton { "Tap" };
    juce::TextButton masterDeckButton { "Tempo Lead A" };
    juce::TextButton resetOutputButton { "Recover Audio" };
    juce::TextButton masterTapButton { "Tap" }, masterKeyLockButton { "Key Lock" };
    juce::TextButton monitorMonoButton { "Mono" };
    juce::TextButton monitorDimButton  { "Dim -12" };
    juce::TextButton monitorMuteButton { "Mute" };
    juce::TextButton resetMetersButton { "Reset Meter" };
    stemdeck::ToolButton masterPlayButton { stemdeck::ToolIcon::play,  "Play All", stemdeck::tokens::c (stemdeck::tokens::selected) };   // header: play/stop ALL decks
    stemdeck::ToolButton topKeepButton    { stemdeck::ToolIcon::keep,  "Keep 2 min", stemdeck::tokens::c (stemdeck::tokens::fgPrimary) };
    stemdeck::ToolButton topRecordButton  { stemdeck::ToolIcon::rec,   "Record",   stemdeck::tokens::c (stemdeck::tokens::danger) };   // header: arm/stop capturing
    stemdeck::ToolButton automixButton    { stemdeck::ToolIcon::magic, "Auto Mix", stemdeck::tokens::c (stemdeck::tokens::warn) };   // header: phrase-aligned auto-transition
    juce::TextButton safeModeButton { "Safe" };   // reversible emergency FX bypass
    juce::Label      automixStatusLabel; // shows the current transition plan / progress
    juce::TextButton camelotButton { "Key" };

    // Automix crossfader ramp (message-thread driven from timerCallback).
    bool          automixRamping   = false;
    int           automixOutDeck   = -1;
    float         automixCfFrom    = 0.0f;
    float         automixCfTo      = 1.0f;
    juce::uint32  automixStartMs   = 0;
    double        automixDurationMs = 0.0;
    void          startAutomix();
    void          updateAutomixRamp();
    juce::TextButton midiLearnButton { "MIDI" };
    juce::Label libraryMetaLabel;   // shows BPM / key / duration for hovered file
    juce::TextButton revealRecordingButton { "Reveal" };
    juce::TextButton reloadIntoDecksButton { "Reload to Channels" };
    juce::TextButton bounceEditsButton { "Bounce edits" };
    juce::TextButton snapToggleButton { "Snap" };
    juce::TextButton razorButton { "Razor" };
    juce::TextButton arrAutomationButton { "Automation" };
    juce::TextButton arrFollowButton { "Follow" };
    juce::ComboBox arrGrid;
    juce::TextButton arrZoomOutButton { "-" }, arrZoomInButton { "+" }, arrZoomFitButton { "Fit" };
    juce::TextButton arrLoopButton { "Loop" };
    juce::TextButton launchAllButton { "Launch" };   // trigger all clip slots at next beat (was cryptic ">>>")
    juce::TextButton playArrButton { "Play" };
    juce::TextButton arrRecordButton { "Record" };
    juce::TextButton arrAddTrackButton { "+ Track" };
    juce::TextButton keepLastButton { "Keep 60s" };
    juce::TextButton previousTakeButton { juce::String::fromUTF8 ("\xe2\x80\xb9 Take") };
    juce::TextButton nextTakeButton { juce::String::fromUTF8 ("Take \xe2\x80\xba") };
    juce::TextButton undoButton { "Undo" };
    juce::TextButton redoButton { "Redo" };
    // The ARRANGER surface owns ~14 components (transport, edit tools, zoom, the
    // timeline itself) whose visibility follows the nav toggle rather than the
    // perform layout. Kept out of resized() so that stays about the perform screen.
    void layoutArrangerSurface (juce::Rectangle<int> bounds);
    void showAddArrangementTrackMenu();
    void showArrangementRouteMenu (int lane);
    // ── Blocks board: the default Perform surface (BlocksPerformView.h) ──────
    stemdeck::blocks::BlocksPerformView blocksView;
    juce::TextButton channelBoardButton { "All channels" };
    stemdeck::blocks::BlocksChannelView channelPage;
    stemdeck::blocks::BlocksMasterView masterPage;
    stemdeck::blocks::BlocksToolsView toolsPage;
    stemdeck::blocks::BlocksExportView exportPage;      // MainPluginEditor_Export.cpp
    stemdeck::blocks::BlocksTrackToolsView trackToolsPage;
    stemdeck::blocks::BlocksSourceView sourcePage;
    juce::String trackToolsNote;                // what the last MIDI export found
    int rollingSlot = -1;                       // channel a held repeat began on
    bool channelPageOpen = false;               // the Blocks page for the focused channel
    bool wantsChannelPage() const;
    void refreshChannelPage();
    void wireChannelPage();
    bool channelDetailOpen = false;             // a channel's own page is showing
    // Beat grid and analysis facts per channel slot, rebuilt only when they change:
    // both copy whole-track vectors, and the beat counter reads them 30 times a second.
    struct BoardTrack
    {
        juce::String stamp;
        stemdeck::blocks::BeatGrid grid;
        double detectedBpm = 0.0;
        bool tempoDisputed = false, keyUnsure = false;
        std::shared_ptr<const stemdeck::blocks::BeatGrid> shared;            // the same grid, for the zoomed waveform
        std::shared_ptr<const std::vector<stemdeck::blocks::SongSection>> sections;
    };
    std::array<std::shared_ptr<const stemdeck::blocks::WaveDetail>, MainPluginProcessor::numDecks> boardDetail;
    void jumpToSection (int slot, int section);
    std::array<BoardTrack, MainPluginProcessor::numDecks> boardTracks;
    void refreshBoardTrack (int slot);
    juce::Rectangle<int> boardReadoutBounds (int slot, bool key) const;   // empty unless the board shows it
    void pickCrossfadeChannel (bool right);
    void wireMixer();
    void refreshMixer();
    std::pair<int, int> crossfadePair() const;   // slots on the left and right ends
    // "Match key" (MainPluginEditor_Blocks.cpp): the moving side of the crossfade takes a
    // key-locked pitch that sits with the other side. Only that channel's Pitch moves.
    struct KeyMove { bool can = false; int slot = -1, leader = -1; float pitch = 0.0f; juce::String title, said; };
    KeyMove planKeyMatch (bool moveRight) const;
    bool matchKeyNow();
    void pushKeysStep (const juce::String& label, int slot);    // undo step: that channel's key settings
    std::vector<int> boardChannels;             // board column -> channel list index
    bool isPerformSurfaceActive() const;
    bool wantsChannelBoard() const;
    void wireChannelBoard();
    void layoutChannelBoard();

    // BLOCKS arrange surface (MainPluginEditor_BlocksArrange.cpp).
    stemdeck::blocks::BlocksArrangeView blocksArrange;
    juce::TextButton arrangeBlocksButton { juce::String::fromUTF8 ("\xe2\x86\x90 Blocks") };
    bool arrangeDetailOpen = false;             // the full track timeline is showing
    int blockLane = -1, blockClip = -1;         // selected block
    double blockDragFrom = 0.0;                 // where the dragged edge was
    bool blockDragMoved = false, blockDragEnd = true;
    int handoverSelected = -1;                  // index into blockHandovers; -1 = a block or nothing
    std::vector<ArrangementRecorderView::Handover> blockHandovers;
    struct HandoverDrag { bool active = false; ArrangementRecorderView::Handover what; double by = 0.0; bool slide = false; };
    HandoverDrag handoverDrag;
    std::shared_ptr<const stemdeck::blocks::BarGrid> takeGrid;   // rebuilt only when its inputs change
    juce::String takeGridKey;
    const stemdeck::blocks::BarGrid& refreshTakeGrid();
    juce::String moveHandoverTo (const ArrangementRecorderView::Handover&, double wanted, stemdeck::blocks::BarGrid::Unit, bool slide);
    juce::String handoverName (const ArrangementRecorderView::Handover&) const;
    void addSongSections (stemdeck::blocks::ArrangeModel&, const stemdeck::blocks::BarGrid&);
    struct SongEnergy { std::atomic<bool> ready { false }; std::vector<float> bars; };
    std::map<juce::String, std::shared_ptr<SongEnergy>> songEnergies;
    ArrangementRecorderView::LaneSnapshot blockDragBefore;
    bool wantsBlocksArrange() const;
    void layoutBlocksArrange();
    void wireBlocksArrange();
    void refreshBlocksArrange();
    void serviceStemPrints();
    void editBlock (const juce::String& label, const std::function<bool()>& edit);   // one undo step, heard at once
    // One undo step that changes the clips themselves (move, split, delete): a copy of the
    // whole arrangement is changed and put back, then committed under `label`.
    bool editClips (const juce::String& label, const std::function<bool (ArrangementRecorderView::LaneSnapshot&)>& change);
    juce::String blockName (int lane, int clip) const;        // "Vocals, block 2"
    juce::String rowName (int lane) const;                    // "Vocals"
    struct Said { stemdeck::blocks::MixSentence words; double until = 0.0; } blockSaid;   // what the last edit did
    void sayBlocks (const juce::String& headline, const juce::String& detail = "Cmd-Z brings it back.");
    double blockMoveFrom = 0.0;                 // where a moved block started
    float rowLevelFrom = 0.0f;                  // a row level drag's starting value
    ArrangementRecorderView::LaneSnapshot rowLevelBefore;
    // Row pitch (MainPluginEditor_RowPitch.cpp): a stem row rendered again from its song
    // at the take's tempo with the row's pitch on that stem. Renders run off the message
    // thread; the row plays its print until its render lands, and exports wait for it.
public:
    // Public only so the render job in MainPluginEditor_RowPitch.cpp can name it.
    struct RowPitchRender { std::atomic<float> progress { 0.0f }; std::atomic<int> state { 0 }; juce::String why; juce::String row; int semitones = 0; bool announced = false; };
private:
    std::map<juce::String, std::shared_ptr<RowPitchRender>> rowPitchRenders;   // by the file it writes
    std::map<juce::String, std::shared_ptr<const stemdeck::stemprint::Redrive>> rowPitchSources;
    std::unique_ptr<juce::ThreadPool> rowPitchPool;
    juce::String rowPitchWhy (int lane) const;                // empty: this row can be pitched
    juce::String rowPitchBusy (int lane) const;               // "Pitching bass, 40%" while it renders
    void setRowPitch (int lane, int semitones);
    void ensureRowPitchRenders();                             // start any render a row's pitch needs
    bool rowPitchPending (juce::String& what) const;
    void serviceRowPitch();                                   // UI tick: a finished render is heard
    static void addStemPitch (stemdeck::stemprint::RenderSpec&, int stem, int semitones);
    void refreshChannelBoard();
    void pushBoardPeaks (int deckSlot);
    bool deckHasWholeStems (int deckSlot) const;   // finished stems, not pieces or quick stems
    stemdeck::blocks::ChannelView modelChannel (int channelIndex) const;
    void goToPerform();
    // Enforces "one primary surface at a time": blanks the perform screen so an
    // overlay (ARRANGER / MIXER / piano roll) does not show decks through its gaps.
    void hidePerformSurface();
    void toggleArrangementPlayback();
    void startArrangementPlayback();
    void restartArrangementIfPlaying();
    void saveProject();
    void loadProject();
    void createSessionSnapshot();
    void restoreLatestSnapshot();
    void repairMissingMedia();
    void showSessionHistory();
    void showDiagnostics();
    void showOnboarding (bool force = false);
    void showExportCenter();
    // ── Export (MainPluginEditor_Export.cpp) ─────────────────────────────────
    void exportMixStems();
    void exportLiveSet();
    void exportTracklist();
    void exportSharePage();
    stemdeck::share::Mix sharePageContents() const;
    double arrangementStamp() const;
    void wireExportPage();
    void layoutExportPage();
    void refreshExportPage();
    void closeExportPage();
    void chooseExportDestination (const juce::String& title, const juce::File& suggested, const juce::String& wildcard, std::function<void (juce::File)> use);
    juce::File exportFolderSuggestion() const;
    bool exportIsBusy();
    std::shared_ptr<stemdeck::offline::ExportControl> beginExport (const juce::String& stage);
    void showExportResult (const juce::String& words, bool warns, const juce::File& file = {});
    bool mixdownClipFor (int lane, const ArrangementRecorderView::LaneClip&, stemdeck::offline::MixdownClip&) const;
    std::vector<std::pair<double, double>> performedTempoCurve() const;      // seconds, bpm; never empty
    stemdeck::session::MixTracklist arrangementTracklist (double targetBpm) const;   // 0 = as performed
    std::shared_ptr<stemdeck::offline::ExportControl> activeExport;          // the one running, or null
    struct { juce::File file; double targetBpm = 0.0, stamp = 0.0; } lastMixExport;       // what a cue sheet is for
    juce::String exportResult; bool exportResultWarns = false; juce::File exportResultFile;
    stemdeck::session::MixTracklist exportList; double exportListStamp = 0.0;
    int exportMissing = 0; bool exportHasParts = false, exportHasSound = false, exportPageOpen = false;
    std::function<juce::File (const juce::File& suggested)> exportDestinationForTests;
    std::function<void (bool ok, const juce::File&)> onExportFinished;       // tests
    void showPerformanceFlow();
    void exportArrangementMixdown (double targetBpm = 0.0);   // 0 = performed tempo
    // The same export written to a given file, no chooser: for tools and tests.
    // laneFilter keeps only the lanes it accepts. False when there is nothing to export.
    struct ArrangementExportResult { bool ok = false; juce::File file; float peak = 0.0f; double integratedLufs = -100.0, truePeakDb = -100.0; };
    bool exportArrangementMixdownTo (const juce::File& destination, double targetBpm,
                                     const std::function<bool (int)>& laneFilter = {},
                                     std::function<void (const ArrangementExportResult&)> onDone = {});
    struct ArrangementExportPlan;
    // targetBpm as in startArrangementExport (0 = performed tempo).
    std::shared_ptr<ArrangementExportPlan> buildArrangementExportPlan (const std::function<bool (int)>& laneFilter, double targetBpm = 0.0);
    struct PrintedBlockRef { size_t mix; int lane; const ArrangementRecorderView::LaneClip* clip; };
    // semitones: the row's pitch, added to the stem's own (0 for a whole channel).
    using RedriveFor = std::function<std::shared_ptr<stemdeck::offline::MixdownRedrive> (const stemdeck::stemprint::ChannelTake&, int stem, int semitones)>;
    // redriveFor set: a tempo re-export, where the channel is rendered again from its source.
    void playChannelsWhole (std::vector<stemdeck::offline::MixdownClip>&, const std::vector<PrintedBlockRef>&, const RedriveFor& redriveFor);
    std::vector<std::pair<double, double>> exportTempoCurve (double& performedBpm, bool& assumed) const;
    // MainPluginEditor_Redrive.cpp: the re-drive for a tempo re-export (empty at the
    // performed tempo), and the channel's own recording or re-drive where nothing was edited.
    RedriveFor makeRedriveFor (double targetBpm);
    void addWholeChannels (std::vector<stemdeck::offline::MixdownClip>&, const std::vector<PrintedBlockRef>&,
                           const std::function<bool (int)>& laneFilter, double targetBpm, const RedriveFor& redriveFor);
public:
    // Seconds of the last export plan that play a channel's own recording, not its prints.
    double getLastWholeChannelSeconds() const noexcept { return lastWholeChannelSeconds; }
    // A tempo re-export renders stems and channels again from their source (one stretch).
    // Off: it stretches the prints, a second stretch (the export before 2026-12-17).
    void setTempoRedrive (bool on) noexcept { tempoRedrive = on; }
    // From the last export plan: clips re-driven, and clips that had to be stretched instead.
    int getLastRedrivenClips() const noexcept { return lastRedrivenClips; }
    int getLastStretchedPrintClips() const noexcept { return lastStretchedPrintClips; }
    juce::String getLastRedriveNotes() const { return lastRedriveNotes; }
private:
    double lastWholeChannelSeconds = 0.0;
    bool tempoRedrive = true;
    int lastRedrivenClips = 0, lastStretchedPrintClips = 0;
    juce::String lastRedriveNotes;
    void startArrangementExport (std::shared_ptr<ArrangementExportPlan>, juce::File destination, double targetBpm,
                                 std::function<void (const ArrangementExportResult&)> onDone);
    void exportArrangementMixdownAtTempo();
    double arrangementPerformedBpm (bool& assumed) const;
    void exportSessionPackage();
    void keepRetrospectiveAudio();
    // Always-on capture: the last two minutes, as an editable take in Arrange. Where it
    // is off (in a host) this saves the last 60 seconds of audio instead.
    void keepLastTwoMinutes();
    juce::File keepFolder;             // tests: where kept takes go. Unset: Music/Songboard/Takes
    void selectPerformanceTake (int delta);
    void syncCurrentTakeToHistory();
    void appendCurrentTakeToHistory();
    std::vector<juce::ValueTree> performanceTakeHistory;
    int selectedPerformanceTake = -1;
    juce::String buildDiagnosticsReport() const;
    static juce::File onboardingMarkerFile();
    void checkpointSessionUndo (const juce::String& label);
    // One Undo for the whole app, in the order things were done (MainPluginEditor_Undo.cpp).
    void undoLastAction();
    void redoLastAction();
    bool stepHistory (bool redo);
    bool takeIsRunning() const;
    void wireHistory();
    void refreshUndoControls();
    juce::String undoStepName (bool redo) const;
    // What a song is called on screen and in the export: its library title, else its file
    // name. songLabel keeps a " · bar 9" suffix (a Session region's label).
    juce::String songTitle (const juce::File& file) const;
    juce::String songLabel (const juce::String& fileStemLabel) const;
    // A take recorded or switched to is one step: undo shows the arrangement from before
    // it again. The recording itself stays in the list of takes.
    juce::ValueTree captureTakeState() const;
    void showTakeState (const juce::ValueTree&);
    void replaceArrangement (const std::function<void()>&);      // keeps the steps recorded before it
    void landTake (const std::function<void()>& load);
    void pushTakeStep (const juce::String& label, juce::ValueTree before);
    juce::ValueTree beforeTake;                                  // set when recording clears the board
    void beginGridEdit (int deckSlot, const juce::String& label);   // call before changing the grid
    stemdeck::EditHistory history;
    // Undoing or redoing a project step reloads the songs, and a song that finishes
    // loading sets its channel's tempo from its analysis. The grid the step restored
    // is put back over that, for a while, until the next step or grid edit.
    juce::Array<juce::ValueTree> gridsAfterRestore;
    double gridsAfterRestoreUntilMs = 0.0;
    void holdRestoredGrids();
    bool restoringHistory = false;       // a step is being performed: nothing it causes is a new step
    static juce::File sessionSnapshotsDirectory();
    juce::ValueTree makeProjectState() const;
    void restoreProjectState (
        const juce::ValueTree& root, const juce::String& sourceLabel,
        const juce::File& projectFile = {});
    void scheduleRecoveryAutosave();
    void offerRecoveryAutosave();
    void reopenLastSession (const juce::ValueTree& snapshot);
    juce::ValueTree makeClosingState() const;
    void saveSessionOnQuit();
    static bool keepAsEarlierVersion (const juce::File& file);
    bool onboardingPending = false;
    static juce::File recoveryAutosaveFile();
    static juce::File recoveryIntentFile();
    void openPianoRollForClip (int lane, int clip);
    juce::Label masterKeyLabel;
    juce::ComboBox masterKey;
    juce::TextButton syncAllDecksButton { "Sync All Channels" };
    juce::ToggleButton stemLinkToggle { "Link Stems" };
    std::unique_ptr<ComboBoxAttachment> masterKeyAttachment;
    // Project key mode (masterKeyMinor). Without it the project key was a bare
    // tonic, and every "match" compared tonics — A minor vs C major read as a
    // 3 st clash although they share every note.
    juce::TextButton masterKeyModeButton { "maj" };
    std::unique_ptr<ButtonAttachment> masterKeyModeAttachment;
    std::unique_ptr<ButtonAttachment> stemLinkAttachment;
    bool stemLinkMirroring = false;
    juce::Label recordStatus;
    stemdeck::RecordingHealthBar recordingHealthBar;
    ArrangementRecorderView arrangementView;
    PianoRollView pianoRoll;
    juce::TextButton pianoRollButton { "Piano Roll" };
    MixerView mixerView;
    // Mix-timeline arrangement overlay (the ARRANGER surface) — draws a live
    // snapshot of the loaded decks: clips, stem-less waveforms, structure, xfader.
    ArrangementView mixArrangeView;
    void refreshMixArrangement();   // rebuild the snapshot session from deck state
    juce::TextButton mixerButton { "Mixer" };
    // SESSION: Ableton-style clip launcher (channels x scenes). Its own primary
    // surface, between Perform and Arrange in the rail.
    juce::TextButton sessionButton { "SESSION" };
    SessionView sessionView;
    void setSessionVisible (bool show);
    void wireSessionView();
    juce::TextButton saveProjButton { "Save" }, openProjButton { "Open" };
    juce::TextButton metronomeButton { "Click" };
    juce::TextButton talkoverButton  { "Talkover" };    // talkover ducking toggle
    juce::TextButton overlapModeButton { "Keep" };   // cycles Keep → Push → Replace
    double arrangementCursorSeconds = 0.0;   // play-start cursor set by clicking the ruler
    int    pianoRollLane = -1;                // which lane/clip the piano roll edits
    int    pianoRollClip = -1;

    // Beat-quantized clip launcher
    double launcherBeatPhase   = 0.0;
    double launcherBeatOriginMs = -1.0;      // wall-clock ms of first beat reference
    std::array<double, MainPluginProcessor::numDecks> pendingSlotSeekSec {}; // -1 = no pending
    double arrangementLoopStart = 0.0, arrangementLoopEnd = 0.0;
    bool   arrangementLoopEnabled = false;
    std::array<PadControls, PadBank::numPads> pads;

    std::unique_ptr<SliderAttachment> crossfaderAttachment, masterBpmAttachment, masterAttachment,
        masterFilterAttachment, limiterAttachment, micGainAttachment;
    std::unique_ptr<ComboBoxAttachment> transitionFromAttachment, transitionToAttachment, crossfaderCurveAttachment;
    std::unique_ptr<ButtonAttachment> crossfaderReverseAttachment;
    std::array<std::unique_ptr<SliderAttachment>, 4> masterStemGainAttachments;
    std::array<std::unique_ptr<ButtonAttachment>, 4> masterStemMuteAttachments, masterStemSoloAttachments;
    std::unique_ptr<ButtonAttachment> hostSyncAttachment, beatSyncAttachment, micMonitorAttachment, liveMidiAttachment;

    juce::FileChooser deckChooser { "Load a track" };
    juce::FileChooser padChooser { "Load a one-shot sample" };
    std::array<juce::String, MainPluginProcessor::numDecks> deckPaths;
    std::array<std::array<juce::String, DeckPlayer::numStemLanes>, MainPluginProcessor::numDecks> deckStemPaths {};
    std::array<bool, MainPluginProcessor::numDecks> lastDeckPlayingUI {};
    std::array<juce::String, MainPluginProcessor::numDecks> lastBeatGridKey {};
    std::array<int, MainPluginProcessor::numDecks> lastWarpMarkerRevision { { -1, -1, -1, -1 } };

    juce::TimeSliceThread browserThread { "StemDeck file browser" };
    juce::WildcardFileFilter browserFilter { "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.m4a;*.ogg", "*", "Audio files" };
    juce::DirectoryContentsList browserContents { &browserFilter, browserThread };
    std::unique_ptr<juce::FileTreeComponent> fileBrowser;
    juce::Label browserFilesLabel, browserPluginsLabel;
    juce::TextEditor explorePluginSearch;
    juce::TextButton explorePluginScanButton { "Scan" };
    juce::ListBox explorePluginList;
    juce::Array<int> explorePluginIndices;
    std::unique_ptr<MusicLibraryView> libraryView;
    juce::TextButton toggleLibraryButton { "LIBRARY" };
    juce::TextButton navDecksButton { "DECKS" };
    // Three destinations mirror the user's actual journey: prepare a Set,
    // Perform it, then Replay/edit the take. Mixer remains a contextual action,
    // not a fourth place the user has to navigate to.
    std::array<juce::Rectangle<int>, 4> navRects {};
    juce::TextButton commandButton { "Search" };
    juce::TextButton inspectorButton { "Inspect" };
    juce::TextButton focusModeButton { "Focus" };
    juce::TextButton performanceFlowButton { "Flow" };
    std::array<juce::TextButton, MainPluginProcessor::numPerformanceScenes> sceneButtons;
    void showCommandPalette();
    std::vector<stemdeck::CommandPalette::Command> buildCommandList() const;
    void showKeyboardShortcutMenu();
    void beginShortcutCapture (int commandId, juce::Component* anchor = nullptr);
    juce::String commandTitle (int commandId) const;
    void showQuickInspector();
    void performCommand (int commandId);
    void requestStems (int deckIndex);       // asks for AI stems, or says why there are none
    void setFocusMode (bool enabled);
    bool focusMode = false;
    bool cpuPressureMode = false;
    int currentUiTimerHz = 10;
    int uiTimerTick = 0;
    juce::uint64 lastAudioBlockCount = 0;
    double lastAudioHeartbeatMs = 0.0;
    bool audioHeartbeatSeen = false;
    bool audioCallbackHealthy = false;
    // Advanced tools (plugin host, master key, AI master, rekordbox, project I/O,
    // limiter/mic/utility chips) are collapsed by default; the visible TOOLS button
    // in the header (plus title double-click) reveals them.
    bool advancedVisible = false;
    bool padsCollapsed = false;   // performance-pads strip collapsed when no pad is loaded
    juce::TextButton advancedToggle { "More" };
    // Channel add/remove (channel architecture). Adding/removing is zero-dropout —
    // the engine swaps an immutable graph snapshot (see GraphSnapshot.h).
    // Per-type strips for non-TrackDeck channels (Input / MIDI Instrument). Deck
    // channels keep their full stem panel; these render beside them (spec §6).
    std::array<std::unique_ptr<stemdeck::ChannelStrip>, MainPluginProcessor::getMaxChannels()> channelStrips;
    void refreshChannelStrips();
    // Shared "add channel" type picker. target=nullptr anchors to the in-layout tile.
    void showAddChannelMenu (juce::Component* target);
    // The always-visible "+" tile at the end of the channel row — makes the channel
    // model discoverable instead of hiding it behind a toolbar button.
    juce::Rectangle<int> addChannelTileBounds;

    juce::TextButton addChannelButton    { "+ Source" };
    juce::TextButton removeChannelButton { "-" };
    juce::TextButton emptyAddSourceButton { "+" };
    // Showcase demo content (fake titles / PLAY-on / demo waveforms / timeline
    // blocks). Off by default — real state only; opt-in via the Settings gear.
    bool showcaseMode = false;
    void setShowcaseMode (bool on);
    juce::TextButton settingsButton;   // gear — discoverable preferences (text set in ctor)
    void showSettingsMenu();
    void showAudioSettings();
    void mouseDoubleClick (const juce::MouseEvent&) override;   // dbl-click title = reveal advanced
    void mouseDown (const juce::MouseEvent&) override;          // header BPM/Key chips
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp   (const juce::MouseEvent&) override;          // disarms BPM-chip drag
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    // Interactive deck header chips + all-deck sync.
    // These are HIT TARGETS (mouseDown/mouseDrag/mouseWheelMove read them, and the
    // tempo panel and Camelot wheel anchor their popups to them), so they are
    // computed in the LAYOUT pass — see layoutDeckHeaderChips(). They used to be
    // assigned inside paint(), which meant a click could only land correctly if a
    // paint had already run at the current size: between a resize and the next
    // paint, every chip hit-test used stale geometry.
    void layoutDeckHeaderChips (int deckIndex);
    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckBpmChipBounds {}, deckKeyChipBounds {},
                                                                        deckSyncChipBounds {}, deckMatchChipBounds {};
    // Row 1 of the deck header: the track name owns the full column width. Row 2
    // carries the numerics + the NEURAL/DSP provenance chip.
    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckNameBounds {}, deckSrcChipBounds {};
    int    bpmDragDeck = -1;
    int    bpmDragStartY = 0;
    double bpmDragStartVal = 120.0;
    void setDeckBpm (int deckIndex, double bpm);
    // The deck's TempoInterpretation (0 normal .. 4 x2/3) and its BPM multiplier.
    int    deckTempoInterpretation (int deckIndex) const;
    double deckTempoFactor (int deckIndex) const;
    void   setDeckTempoInterpretation (int deckIndex, int choice);
    stemdeck::TempoPanelModel makeTempoPanelModel (int deckIndex) const;
    void showKeyMenuForDeck (int deckIndex);
    void syncBpmAll();   // warp all decks to the master deck's tempo (hotkey B)
    void syncKeyAll();   // harmonically match all decks to the master deck (hotkey K)
    void showMasterDeckMenu();
    juce::TextButton syncBpmButton { "BPM" };   // in the SYNC panel; header supplies "sync"
    juce::TextButton syncKeyButton { "Key" };
    // Master deck = sync reference. Auto-follows the last deck to start playing;
    // click a deck's letter badge to override.
    int masterDeckIndex = 0;
    std::array<juce::Rectangle<int>, MainPluginProcessor::numDecks> deckBadgeBounds {};
    void setMasterDeck (int deckIndex);
    bool libraryVisible = false;
    juce::TextButton toggleBrowserButton { "PERFORMANCE" };
    juce::TextButton browserUpButton { "Up" };
    juce::TextButton browserHomeButton { "Home" };
    juce::Label browserPathLabel;
    juce::Rectangle<int> browserPanelBounds, browserTitleBounds;
    bool browserVisible = false;

    // Perform HUD: one calm, game-like objective plus three legible system
    // signals. It replaces another row of knobs with an obvious next action.
    juce::Rectangle<int> performanceCoachBounds {};

    static juce::String deckPrefix (int deckIndex);
    static juce::String deckLabel (int deckIndex);
    static juce::String padKeyLabel (int padIndex);
    static int padIndexForKeyPress (const juce::KeyPress& key);

    void setupDeck (DeckControls& controls, const juce::String& prefix, const juce::String& playText);
    void setupSlider (juce::Slider& slider, bool rotary, const juce::String& suffix = {});
    void setupButton (juce::Button& button);
    // .stemdeck project schema. v2 added the full processor state (params, channel
    // list, file assignments); v1 files carry only the arrangement + piano roll and
    // still load. Bump when a stored value's MEANING changes, and migrate on load.
    static constexpr int kProjectVersion = 2;

    void setupComboBox (juce::ComboBox& comboBox);
    // Enable/disable the +CH / -CH buttons at the pool limits and show the count.
    void refreshChannelButtons();
    void openDeckChooser (int deckIndex);
    void requestDeckLoad (int deckIndex, const juce::File& file,
                          std::function<void(bool)> completion = {});
    void requestDeckStemLoad (int deckIndex, int stemLaneIndex, const juce::File& file);
    void requestDeckClear (int deckIndex);
    void requestChannelRemoval (int channelIndex);
    void openDeckStemChooser (int deckIndex, int stemLaneIndex);
    void applyExtractedMelody (int deckIndex, const std::vector<MelodyExtractor::Note>& notes, bool neural = false);
    void applyExtractedDrums (int deckIndex, const std::vector<MelodyExtractor::Note>& hits);
    void openPadChooser (int padIndex);

    // Toolbox tab helpers
    void setupToolTabs (int deckIndex);
    void setDeckToolTab (int deckIndex, int tab);
    void refreshFxScopes();
    void showFxTargetMenu (int targetKind = -1);
    void applyDeckToolTabVisibility (int deckIndex);

    // Hot cue helpers
    void setupHotCueButtons (int deckIndex);
    void handleHotCuePress (int deckIndex, int cueIndex, juce::ModifierKeys mods);
    void refreshHotCueButtonColours (int deckIndex);
    void updateWaveformHotCues (int deckIndex);

    // Loop helpers
    void setupLoopControls (int deckIndex);
    void updateLoopButtonStates (int deckIndex);
    void updateWaveformLoopRegion (int deckIndex);
    double quantizedDeckPosition (int deckIndex, double seconds) const;

    // Slip + loop roll helpers
    void setupSlipAndRoll (int deckIndex);
    void updateSlipButtonState (int deckIndex);

    // Superknob / FX macro helpers
    void setupMacroKnob (int deckIndex);

    // Follow action + launcher helpers
    void showFollowActionMenu (int laneIndex, int clipIndex);
    void applyFollowAction (int laneIndex, int clipIndex);

    // UI helpers
    void showCamelotWheel (int deckIndex);
    void showTempoPanel (int deckIndex);   // §5 unified tempo panel, opened from the BPM chip
    // Structure segmentation scans the loaded track and must never run at the UI
    // timer rate. This signature lets the mix-arrangement snapshot rebuild only
    // when its musical source changes.
    juce::String mixArrangementStateKey;
    void applyPerStemKeyLock (int deckIndex, int semitones);   // §7 tier-2: tonal stems only, drums untouched
    // Retroactive MASTER tempo lane, normalised (beat 0..1, bpm). Edited in the tempo
    // panel; folded into the session (as beats) when the mix arrangement is built.
    std::vector<std::pair<float, double>> masterTempoLaneNorm;
    void showLibraryMeta (const juce::File& file);
    void updateMidiLearnUI();
    void setupMidiContextTargets();
    void showMidiTargetContextMenu (const juce::String& type,
                                    const juce::String& targetName,
                                    juce::Component* anchor);

    void toggleRecording();
    void requestRecording (int countInBars);
    void startRecordingNow (const juce::File& destination);
    bool recordingPreflight (const juce::File& destination);
    void revealLastRecording();
    void reloadLastRecordingIntoDecks();
    void loadLastArrangementIntoView (juce::String statusLine);
    void syncAllDecksTo (int sourceDeckIndex);
    void showSyncAllDecksMenu();
    void setupFileBrowser();
    void toggleFileBrowser();
    void setupLibrary();
    void toggleLibrary();
    void browserNavigateTo (const juce::File& folder);
    void browserNavigateUp();
    void bounceArrangementEdits();
    void refreshHostPluginChoices();
    void rebuildExplorePluginList();
    void loadHostPluginToChain (int pluginIndex, int chainIndex,
                                const juce::String& destinationName);
    void runPluginHostScan();
    void showSattariFxMenu();   // curated Sattari-suite FX loader for the selected chain
    void loadSelectedHostPlugin();
    void refreshUserPresets();
    void saveCurrentAsUserPreset();
    void timerCallback() override;
    juce::String supportedPattern() const;

    void selectionChanged() override {}
    void fileClicked (const juce::File&, const juce::MouseEvent&) override {}
    void fileDoubleClicked (const juce::File& file) override;
    void browserRootChanged (const juce::File&) override {}

    // Explore plugin list model.
    int getNumRows() override;
    void paintListBoxItem (int row, juce::Graphics&, int width, int height,
                           bool selected) override;
    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override;
    juce::var getDragSourceDescription (const juce::SparseSet<int>& rows) override;
    bool mayDragToExternalWindows() const override { return false; }

    // One drag router covers library rows, Explore files, Finder files, decks,
    // performance pads and every live FX destination.
    using DragDetails = juce::DragAndDropTarget::SourceDetails;
    bool isInterestedInDragSource (const DragDetails&) override;
    void itemDragEnter (const DragDetails&) override;
    void itemDragMove (const DragDetails&) override;
    void itemDragExit (const DragDetails&) override;
    void itemDropped (const DragDetails&) override;
    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void fileDragEnter (const juce::StringArray&, int x, int y) override;
    void fileDragMove (const juce::StringArray&, int x, int y) override;
    void fileDragExit (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray&, int x, int y) override;
    bool shouldDropFilesWhenDraggedExternally (const DragDetails&, juce::StringArray&,
                                               bool& canMoveFiles) override;

    struct DropTarget
    {
        enum class Kind { none, deck, pad, explorer, arrangement, pluginChain } kind = Kind::none;
        int index = -1;
        int chain = -1;
        juce::Point<int> localPoint;
        juce::Rectangle<int> bounds;
        juce::String label;
        juce::Colour colour { juce::Colours::transparentBlack };
    };
    DropTarget findDropTarget (juce::Point<int> point, bool pluginPayload) const;
    void updateDropTarget (juce::Point<int> point, bool pluginPayload);
    void clearDropTarget();
    void handleAudioDrop (const juce::File&, const DropTarget&);
    void handleAudioFilesDrop (const juce::Array<juce::File>&, const DropTarget&);
    DropTarget activeDropTarget;

    void parameterChanged (const juce::String& parameterID, float newValue) override;
    static int parseDeckIndexFromParamID (const juce::String& id);
    static int parseStemLaneFromParamID (const juce::String& id);

    // ── Motion state (eased in timerCallback @30Hz) ─────────────────────────
    std::array<double, 8> padFlashMs {};                    // pad-trigger flash stamps
    juce::File pendingRecordingFile;
    juce::ValueTree pendingOverdubBase;
    double pendingOverdubStartSeconds = 0.0;
    double pendingRecordingStartMs = 0.0;
    bool restoreMetronomeAfterCountIn = false;
    int healthRefreshTick = 0;
    int cachedDiskMinutes = -1;
    juce::uint32 lastAutosaveMs = 0;
    bool recoveryDecisionMade = false;
    std::shared_ptr<std::atomic<bool>> autosaveInFlight {
        std::make_shared<std::atomic<bool>> (false)
    };
    // Own every editor background task. Detached workers could outlive both the
    // editor and processor during plugin-window teardown.
    juce::ThreadPool uiWorkPool { 2 };
    juce::ThreadPool autosavePool { 1 };
    // Activates every setTooltip() in the app (they are inert without a window).
    juce::TooltipWindow tooltipWindow { this, 400 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainPluginEditor)
};
