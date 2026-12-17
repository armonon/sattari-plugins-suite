// MainPluginEditor — one Undo for the whole app.
//
// Arrangement edits, session changes (a channel added or removed, a project opened, a
// take switched) and beat-grid edits used to keep three separate stacks, so Undo took
// back whichever kind the screen in front happened to ask for. EditHistory keeps the
// order they were really done in; each step still goes back by its own means.
//
// A running take is never touched: steps are refused while one records. A finished take
// starts a new history, because going back past it would take it off the screen.
#include "MainPluginEditor.h"
#include "MainPluginEditorInternal.h"

using namespace sdedit;
using Kind = stemdeck::EditHistory::Kind;

bool MainPluginEditor::takeIsRunning() const
{
    return processorRef.isMasterRecording() || processorRef.isIntentCaptureActive();
}

juce::String MainPluginEditor::undoStepName (bool redo) const { return redo ? history.redoLabel() : history.undoLabel(); }

void MainPluginEditor::wireHistory()
{
    arrangementView.onEditCommitted = [this] (const juce::String& label)
    {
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
    const int dropped = history.push ({ Kind::session, label, makeProjectState() }, arrangementView.undoDepth());
    arrangementView.clearRedo();
    arrangementView.dropOldestUndo (dropped);
    refreshUndoControls();
}

void MainPluginEditor::beginGridEdit (int deckSlot, const juce::String& label)
{
    processorRef.beginDeckBeatGridEdit (deckSlot, label);
    if (restoringHistory) return;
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
    // A grid drag that changed nothing is not a step worth a key press.
    while (! redo && history.canUndo() && history.nextUndo().kind == Kind::grid
           && processorRef.captureDeckGridState (history.nextUndo().state.getProperty ("deck", -1)).isEquivalentTo (history.nextUndo().state))
        history.dropLast();
    if (redo ? ! history.canRedo() : ! history.canUndo()) { say ("Nothing to " + verb.toLowerCase()); refreshUndoControls(); return false; }

    const auto step = redo ? history.nextRedo() : history.nextUndo();
    juce::ValueTree now;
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
                break;
            case Kind::grid:
                now = processorRef.captureDeckGridState (step.state.getProperty ("deck", -1));
                processorRef.restoreDeckGridState (step.state);
                break;
        }
    }
    if (redo) history.redoneWith (now); else history.undoneWith (now);
    handoverDrag = {};
    say (verb + ": " + step.label);
    refreshUndoControls();
    refreshBlocksArrange();
    if (blocksArrange.isVisible()) blocksArrange.peaksChanged();
    return true;
}
