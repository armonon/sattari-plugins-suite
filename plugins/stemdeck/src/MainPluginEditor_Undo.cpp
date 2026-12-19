// MainPluginEditor — one Undo for the whole app.
//
// Arrangement edits, session changes (a channel added or removed, a project opened, a
// take switched) and beat-grid edits used to keep three separate stacks, so Undo took
// back whichever kind the screen in front happened to ask for. EditHistory keeps the
// order they were really done in; each step still goes back by its own means.
//
// A running take is never touched: steps are refused while one records. A finished take
// is a step like any other. Undoing it shows the arrangement from before it, with every
// edit made there still undoable, and the recording stays in the list of takes.
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"

using namespace sdedit;
using Kind = stemdeck::EditHistory::Kind;

bool MainPluginEditor::takeIsRunning() const
{
    return processorRef.isMasterRecording() || processorRef.isIntentCaptureActive();
}

juce::String MainPluginEditor::undoStepName (bool redo) const { return redo ? history.redoLabel() : history.undoLabel(); }

juce::String MainPluginEditor::songTitle (const juce::File& file) const
{
    const auto title = libraryView != nullptr ? libraryView->titleFor (file) : juce::String();
    return title.isNotEmpty() ? title : file.getFileNameWithoutExtension();
}

juce::String MainPluginEditor::songLabel (const juce::String& label) const
{
    const juce::String bar (juce::CharPointer_UTF8 (" \xc2\xb7 bar "));
    const int cut = label.lastIndexOf (bar);
    const auto song = cut > 0 ? label.substring (0, cut) : label;
    const auto title = libraryView != nullptr && song.isNotEmpty() ? libraryView->titleForName (song) : juce::String();
    return title.isEmpty() ? label : title + (cut > 0 ? label.substring (cut) : juce::String());
}

void MainPluginEditor::wireHistory()
{
    arrangementView.onEditCommitted = [this] (const juce::String& label)
    {
        if (! restoringHistory) gridsAfterRestore.clear();
        if (! restoringHistory) history.push ({ Kind::arrangement, label, {} }, arrangementView.undoDepth());
        refreshUndoControls();
    };
    arrangementView.onHistoryCleared = [this]
    {
        if (restoringHistory) return;
        history.clear();
        refreshUndoControls();
    };
    arrangementView.onUndoRequest = [this] (bool redo) { stepHistory (redo); };
    arrangementView.undoStepName = [this] (bool redo) { return undoStepName (redo); };
    undoButton.setComponentID ("undo");
    redoButton.setComponentID ("redo");
    refreshUndoControls();
}

void MainPluginEditor::refreshUndoControls()
{
    const bool running = takeIsRunning();
    const auto show = [&] (juce::TextButton& b, const char* verb, bool can, const juce::String& step)
    {
        b.setEnabled (can && ! running);
        const auto full = can ? juce::String (verb) + ": " + step : juce::String (verb);
        const auto tip = running ? juce::String (verb) + " waits until this take has stopped" : can ? full : "Nothing to " + juce::String (verb).toLowerCase();
        if (b.getTitle() != full) b.setTitle (full);
        if (b.getTooltip() != tip) b.setTooltip (tip);
    };
    show (undoButton, "Undo", history.canUndo(), history.undoLabel());
    show (redoButton, "Redo", history.canRedo(), history.redoLabel());
}

void MainPluginEditor::checkpointSessionUndo (const juce::String& label)
{
    if (restoringHistory) return;
    // Any arrangement steps older than the oldest project kept go with it.
    gridsAfterRestore.clear();
    const int dropped = history.push ({ Kind::session, label, makeProjectState() }, arrangementView.undoDepth());
    arrangementView.clearRedo();
    arrangementView.dropOldestUndo (dropped);
    refreshUndoControls();
}

namespace
{
// Which recording an arrangement belongs to: the file on its master lane.
juce::String takeFileOf (const juce::ValueTree& arrangement)
{
    for (const auto& lane : arrangement)
        if (lane.getProperty ("role").toString() == "master_reference")
            if (const auto clip = lane.getChildWithName ("CLIP"); clip.isValid()) return clip.getProperty ("file").toString();
    return {};
}
}

void MainPluginEditor::replaceArrangement (const std::function<void()>& change)
{
    const juce::ScopedValueSetter<bool> keep (restoringHistory, true);
    auto stacks = arrangementView.takeUndoStacks();
    change();
    arrangementView.setUndoStacks (std::move (stacks));
    blockLane = blockClip = handoverSelected = -1;
    handoverDrag = {};
    takeGrid = nullptr;
}

juce::ValueTree MainPluginEditor::captureTakeState() const
{
    juce::ValueTree state ("TAKE");
    state.setProperty ("selected", selectedPerformanceTake, nullptr);
    if (arrangementView.hasArrangement()) state.appendChild (arrangementView.toState(), nullptr);
    return state;
}

void MainPluginEditor::showTakeState (const juce::ValueTree& state)
{
    syncCurrentTakeToHistory();              // what is leaving the screen stays in the list
    const auto arrangement = state.getChildWithName ("ARRANGEMENT");
    replaceArrangement ([&] { if (arrangement.isValid()) arrangementView.fromState (arrangement); else arrangementView.clearArrangement(); });
    int at = state.getProperty ("selected", -1);
    const auto file = takeFileOf (arrangement);
    const auto belongs = [&] (int i) { return juce::isPositiveAndBelow (i, (int) performanceTakeHistory.size()) && takeFileOf (performanceTakeHistory[(size_t) i]) == file; };
    if (! belongs (at))                      // the list changed since: go by the recording, not the number
    {
        at = -1;
        for (int i = 0; i < (int) performanceTakeHistory.size() && file.isNotEmpty(); ++i) if (belongs (i)) at = i;
    }
    selectedPerformanceTake = arrangement.isValid() ? at : -1;
    refreshMixArrangement();
}

void MainPluginEditor::pushTakeStep (const juce::String& label, juce::ValueTree before)
{
    if (restoringHistory) return;
    gridsAfterRestore.clear();
    const int dropped = history.push ({ Kind::take, label, std::move (before) }, arrangementView.undoDepth());
    arrangementView.clearRedo();
    arrangementView.dropOldestUndo (dropped);
    refreshUndoControls();
}

void MainPluginEditor::landTake (const std::function<void()>& load)
{
    auto before = beforeTake.isValid() ? std::exchange (beforeTake, {}) : captureTakeState();
    replaceArrangement (load);
    pushTakeStep ("Record take " + juce::String (juce::jmax (1, (int) performanceTakeHistory.size())), std::move (before));
}

void MainPluginEditor::pushKeysStep (const juce::String& label, int slot)
{
    if (restoringHistory || ! juce::isPositiveAndBelow (slot, MainPluginProcessor::numDecks)) return;
    juce::ValueTree state ("KEYS");
    for (const auto* name : { "Pitch", "KeyLock", "KeyTarget", "KeyMatch" })
        if (const auto* p = processorRef.parameters().getParameter (deckPrefix (slot) + name))
            state.setProperty (deckPrefix (slot) + name, p->getValue(), nullptr);
    history.push ({ Kind::keys, label, state }, arrangementView.undoDepth());
    arrangementView.clearRedo();
    refreshUndoControls();
}

void MainPluginEditor::beginGridEdit (int deckSlot, const juce::String& label)
{
    processorRef.beginDeckBeatGridEdit (deckSlot, label);
    if (restoringHistory) return;
    // The grid edit before this one changed nothing (a click without a drag): it is not a
    // step worth a key press. Judged now, not at undo time, because reloading a channel
    // can put a tempo back by itself and make a real step look empty.
    if (history.canUndo() && history.nextUndo().kind == Kind::grid && (int) history.nextUndo().state.getProperty ("deck", -1) == deckSlot
        && processorRef.captureDeckGridState (deckSlot).isEquivalentTo (history.nextUndo().state))
        history.dropLast();
    gridsAfterRestore.clear();
    history.push ({ Kind::grid, label + ", channel " + juce::String::charToString ((juce::juce_wchar) ('A' + deckSlot)),
                    processorRef.captureDeckGridState (deckSlot) }, arrangementView.undoDepth());
    arrangementView.clearRedo();
    refreshUndoControls();
}

void MainPluginEditor::undoLastAction() { stepHistory (false); }
void MainPluginEditor::redoLastAction() { stepHistory (true); }

bool MainPluginEditor::stepHistory (bool redo)
{
    const auto say = [this] (const juce::String& s) { recordStatus.setText (s, juce::dontSendNotification); };
    const juce::String verb = redo ? "Redo" : "Undo";
    if (takeIsRunning()) { say (verb + " waits until this take has stopped"); return false; }
    if (redo ? ! history.canRedo() : ! history.canUndo()) { say ("Nothing to " + verb.toLowerCase()); refreshUndoControls(); return false; }

    const auto step = redo ? history.nextRedo() : history.nextUndo();
    juce::ValueTree now;
    juce::String more;
    {
        const juce::ScopedValueSetter<bool> quiet (restoringHistory, true);
        switch (step.kind)
        {
            case Kind::arrangement:
                if (redo) arrangementView.redo(); else arrangementView.undo();
                // Loading a project or take dropped the waveforms of files only the older state uses.
                arrangementView.reloadClipThumbs();
                restartArrangementIfPlaying();
                break;
            case Kind::session:
                now = makeProjectState();
                restoreProjectState (step.state, (redo ? "redo: " : "undo: ") + step.label);
                for (int d = 0; d < MainPluginProcessor::numDecks; ++d) gridsAfterRestore.add (processorRef.captureDeckGridState (d));
                gridsAfterRestoreUntilMs = juce::Time::getMillisecondCounterHiRes() + 30000.0;
                // That project is older than the takes just undone. They are recordings:
                // they stay in the list whatever is edited next.
                if (! redo)
                    for (const auto& later : history.undoneSteps())
                        if (const auto take = later.state.getChildWithName ("ARRANGEMENT"); later.kind == Kind::take && take.isValid())
                            if (const auto file = takeFileOf (take); file.isNotEmpty()
                                && std::none_of (performanceTakeHistory.begin(), performanceTakeHistory.end(), [&] (const auto& t) { return takeFileOf (t) == file; }))
                                performanceTakeHistory.push_back (take.createCopy());
                break;
            case Kind::take:
                now = captureTakeState();
                showTakeState (step.state);
                arrangementView.reloadClipThumbs();
                restartArrangementIfPlaying();
                if (! redo && step.label.startsWith ("Record")) more = ". The recording is kept in the list of takes";
                break;
            case Kind::grid:
                now = processorRef.captureDeckGridState (step.state.getProperty ("deck", -1));
                processorRef.restoreDeckGridState (step.state);
                break;
            case Kind::keys:
            {
                // A channel's key settings: each parameter back as it was, through the host,
                // so the change is captured like any other move.
                now = step.state.createCopy();
                for (int i = 0; i < step.state.getNumProperties(); ++i)
                {
                    const auto id = step.state.getPropertyName (i);
                    if (auto* p = processorRef.parameters().getParameter (id.toString()))
                    {
                        now.setProperty (id, p->getValue(), nullptr);
                        p->setValueNotifyingHost ((float) step.state.getProperty (id));
                    }
                }
                refreshChannelBoard();
                break;
            }
        }
    }
    if (redo) history.redoneWith (now); else history.undoneWith (now);
    handoverDrag = {};
    say (verb + ": " + step.label + more);
    refreshUndoControls();
    refreshBlocksArrange();
    if (blocksArrange.isVisible()) blocksArrange.peaksChanged();
    return true;
}

void MainPluginEditor::holdRestoredGrids()
{
    if (gridsAfterRestore.isEmpty()) return;
    if (takeIsRunning() || juce::Time::getMillisecondCounterHiRes() > gridsAfterRestoreUntilMs) { gridsAfterRestore.clear(); return; }
    const juce::ScopedValueSetter<bool> quiet (restoringHistory, true);
    for (int i = gridsAfterRestore.size(); --i >= 0;)
    {
        const auto grid = gridsAfterRestore[i];
        const int deck = grid.getProperty ("deck", -1);
        if (processorRef.captureDeckGridState (deck).isEquivalentTo (grid)) continue;      // not loaded yet
        // Changed: put the step's grid back only when the change is the load setting the
        // analysed tempo. Anything else is the user's own move, and it stands.
        const auto* bpm = processorRef.parameters().getParameter ("deck" + juce::String::charToString ((juce::juce_wchar) ('A' + deck)) + "Bpm");
        const float analysed = processorRef.getDeckAnalysis (deck).detectedBpm;
        if (bpm != nullptr && analysed > 1.0f
            && std::abs (bpm->convertFrom0to1 (bpm->getValue()) - juce::jlimit (40.0f, 240.0f, analysed)) < 0.005f)
            processorRef.restoreDeckGridState (grid);
        gridsAfterRestore.remove (i);
    }
}
