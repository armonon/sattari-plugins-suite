// SPDX-License-Identifier: AGPL-3.0-or-later
#include "PluginProcessor.h"

// Undo and redo, user-gesture recording, scenes and A/B (split from PluginProcessor.cpp).

using namespace ve;
namespace vr = ve::rack;

// ---- Undo: one step per edit, recorded centrally (S2, S4) ----

VocalEngineProcessor::InternalEdit::InternalEdit (VocalEngineProcessor& o)
    : owner (o), previous (o.internalThread.load())
{
    ++owner.internalDepth;   // the caller holds storageLock
    owner.internalThread.store (juce::Thread::getCurrentThreadId());
}

VocalEngineProcessor::InternalEdit::~InternalEdit()
{
    if (--owner.internalDepth == 0) owner.internalThread.store (nullptr);
    else owner.internalThread.store (previous);
}

VocalEngineProcessor::OneUndoStep::OneUndoStep (VocalEngineProcessor& o)
    : owner (o), lock (o.storageLock)
{
    owner.captureUndo();
    ++owner.undoBatchDepth;
    internal = std::make_unique<InternalEdit> (owner);   // its parameter gestures are not user gestures
}

VocalEngineProcessor::OneUndoStep::~OneUndoStep()
{
    internal.reset();
    --owner.undoBatchDepth;
}

bool VocalEngineProcessor::internalEditOnThisThread() const noexcept
{
    return internalThread.load() == juce::Thread::getCurrentThreadId();
}

VocalEngineProcessor::HistoryState VocalEngineProcessor::historyState()
{
    const juce::ScopedLock lock (storageLock);
    HistoryState h;
    h.live = snapshot();
    h.scenes = scenes.slots;
    h.comparisons = comparisons.slots;
    h.scene = scenes.index;
    h.ab = comparisons.index;
    return h;
}

void VocalEngineProcessor::restoreHistory (const HistoryState& h)
{
    const juce::ScopedLock lock (storageLock);
    scenes.slots = h.scenes;
    comparisons.slots = h.comparisons;
    scenes.index = h.scene;
    comparisons.index = h.ab;
    activeABSide.store (comparisons.index);
    {
        const juce::ScopedLock prep (prepareLock);
        for (const auto& t : scenes.slots) prepareTypesIn (t);
        for (const auto& t : comparisons.slots) prepareTypesIn (t);
    }
    restore (h.live, (int) h.live.getProperty ("preset", 0));
}

bool VocalEngineProcessor::recordStep (HistoryState h)
{
    const juce::ScopedLock lock (storageLock);
    if (undoBatchDepth > 0) return false;   // inside a OneUndoStep: its first capture covers it
    const auto sameTree = [] (const juce::ValueTree& a, const juce::ValueTree& b) { return a == b || a.isEquivalentTo (b); };
    const bool recorded = history.captureUnlessSame (std::move (h), [&] (const HistoryState& a, const HistoryState& b)
    {
        if (a.scene != b.scene || a.ab != b.ab) return false;
        for (size_t i = 0; i < a.scenes.size(); ++i) if (! sameTree (a.scenes[i], b.scenes[i])) return false;
        for (size_t i = 0; i < a.comparisons.size(); ++i) if (! sameTree (a.comparisons[i], b.comparisons[i])) return false;
        return a.live.isEquivalentTo (b.live);
    });
    if (recorded && ! pinEditOpen) pinCoalesceEp = -1;   // any other step ends a pin's coalescing
    return recorded;
}

void VocalEngineProcessor::captureUndo()
{
    flushPendingGestureUndo();   // a gesture that just ended lands before this step
    const juce::ScopedLock lock (storageLock);
    recordStep (historyState());
}

// User gestures on host parameters record one undo step each, holding the values from before
// the gesture. The processor's own changes (presets, recalls, plans, rack edits) are not user
// gestures: they record their own single step (InternalEdit). Nothing here runs on the audio
// thread except lock-free stores.
void VocalEngineProcessor::parameterGestureChanged (int index, bool starting)
{
    if (! juce::isPositiveAndBelow (index, numParams) || internalEditOnThisThread()) return;
    // Lock-free stores only, on every thread: JUCE holds the parameter's listener lock while it
    // calls us, and restore() holds storageLock while it sets parameters, so taking storageLock
    // here could deadlock. The step is recorded when the gesture ends, on the message thread.
    if (starting)
    {
        gestureEpoch.fetch_add (1);   // a begin separates the gestures that ended before it
        gestureStartValue[(size_t) index].store (getParameters()[index]->getValue());
        gestureStartPending[(size_t) index].store (true);   // "open": a later begin just restarts it
        return;
    }
    if (! gestureStartPending[(size_t) index].exchange (false)) return;   // an end without a begin
    const float start = gestureStartValue[(size_t) index].load();
    const float end = getParameters()[index]->getValue();
    if (! pushGestureEnd (index, start, end, gestureEpoch.load()))
    {
        // The queue is full (hundreds of gestures with no message thread running): fall back to
        // one merged step for these, rather than losing them.
        gestureFallbackStart[(size_t) index].store (start);
        gestureEndPending[(size_t) index].store (true);
    }
    gesturesPending.store (true);
    // Hosts may end gestures on any thread, the audio thread included: no triggerAsyncUpdate()
    // there. The timer records it within a frame, and every history operation flushes first.
    if (juce::MessageManager::existsAndIsCurrentThread()) triggerAsyncUpdate();
    else audioWantsUpdate.store (true);
}

// Multi-producer, single-consumer: a producer claims a ticket with a compare-exchange (never
// past the consumer by more than the ring), fills the slot, then publishes it through `seq`.
bool VocalEngineProcessor::pushGestureEnd (int index, float start, float end, uint32_t epoch) noexcept
{
    uint32_t ticket = gestureWrite.load();
    do
    {
        if (ticket - gestureReadPublished.load() >= (uint32_t) gestureRing.size()) return false;
    } while (! gestureWrite.compare_exchange_weak (ticket, ticket + 1));
    auto& slot = gestureRing[ticket % gestureRing.size()];
    slot.index = index; slot.start = start; slot.end = end; slot.epoch = epoch;
    slot.seq.store (ticket + 1, std::memory_order_release);
    return true;
}

// Each group of gestures that ended together (an XY control ending two at once, with no begin
// in between) is one step; groups are recorded in the order they ended, from any thread. Only
// gestures that changed their value count: a click that moves nothing leaves the history (and
// Redo) alone. A begin without an end never records and never blocks other gestures. Message
// thread only; history operations flush first.
void VocalEngineProcessor::flushPendingGestureUndo()
{
    if (! juce::MessageManager::existsAndIsCurrentThread() || ! gesturesPending.exchange (false)) return;

    struct Ended { int index; float start; uint32_t group; };
    std::vector<Ended> ended;
    uint32_t read = gestureReadPublished.load();
    for (;; ++read)
    {
        auto& slot = gestureRing[read % gestureRing.size()];
        if (slot.seq.load (std::memory_order_acquire) != read + 1) break;   // empty, or still being written
        const bool beforeLoad = (int32_t) (read - gestureDiscardBelow.load()) < 0;
        if (! beforeLoad && ! juce::approximatelyEqual (slot.start, slot.end)) ended.push_back ({ slot.index, slot.start, slot.epoch });
        slot.seq.store (0, std::memory_order_relaxed);
        gestureReadPublished.store (read + 1);
    }
    if (read != gestureWrite.load()) gesturesPending.store (true);   // a slot was still being written: next flush
    // Gestures that did not fit in the queue: one more step, after the queued ones.
    for (int i = 0; i < numParams; ++i)
        if (gestureEndPending[(size_t) i].exchange (false))
        {
            const float start = gestureFallbackStart[(size_t) i].load();
            if (! juce::approximatelyEqual (start, getParameters()[i]->getValue()))
                ended.push_back ({ i, start, std::numeric_limits<uint32_t>::max() });
        }
    if (ended.empty()) return;

    const juce::ScopedLock lock (storageLock);
    const auto current = historyState();
    // The state before group k is now, with every parameter moved by group k or a later one put
    // back to the start value of its earliest such gesture.
    for (size_t first = 0; first < ended.size();)
    {
        size_t next = first;
        while (next < ended.size() && ended[next].group == ended[first].group) ++next;
        auto h = current;
        h.live = current.live.createCopy();
        std::vector<bool> patched ((size_t) numParams, false);
        for (size_t e = first; e < ended.size(); ++e)
        {
            const auto& g = ended[e];
            if (patched[(size_t) g.index]) continue;
            patched[(size_t) g.index] = true;
            if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (getParameters()[g.index]))
            {
                auto child = h.live.getChildWithProperty ("id", ranged->paramID);
                if (child.isValid()) child.setProperty ("value", ranged->convertFrom0to1 (g.start), nullptr);
            }
        }
        recordStep (std::move (h));
        first = next;
    }
}

bool VocalEngineProcessor::canUndo() const
{
    const_cast<VocalEngineProcessor*> (this)->flushPendingGestureUndo();
    const juce::ScopedLock lock (storageLock);
    return history.canUndo();
}
bool VocalEngineProcessor::canRedo() const
{
    const_cast<VocalEngineProcessor*> (this)->flushPendingGestureUndo();
    const juce::ScopedLock lock (storageLock);
    return history.canRedo();
}
void VocalEngineProcessor::undo()
{
    flushPendingGestureUndo();
    const juce::ScopedLock lock (storageLock);
    pinCoalesceEp = -1;
    history.undo ([this] { return historyState(); }, [this] (const HistoryState& h) { restoreHistory (h); });
}
void VocalEngineProcessor::redo()
{
    flushPendingGestureUndo();
    const juce::ScopedLock lock (storageLock);
    pinCoalesceEp = -1;
    history.redo ([this] { return historyState(); }, [this] (const HistoryState& h) { restoreHistory (h); });
}
void VocalEngineProcessor::selectScene (int index)
{
    const juce::ScopedLock lock (storageLock);
    scenes.select (index, [this] { captureUndo(); }, [this] { return snapshot(); },
                   [this] (const juce::ValueTree& s) { restore (s, (int) s.getProperty ("preset", 0)); });
}
int VocalEngineProcessor::selectedScene() const { const juce::ScopedLock lock (storageLock); return scenes.index; }
void VocalEngineProcessor::selectAB (int index)
{
    const juce::ScopedLock lock (storageLock);
    comparisons.select (index, [this] { captureUndo(); }, [this] { return snapshot(); },
                        [this] (const juce::ValueTree& s) { restore (s, (int) s.getProperty ("preset", 0)); });
    activeABSide.store (comparisons.index);
}
int VocalEngineProcessor::selectedAB() const { const juce::ScopedLock lock (storageLock); return comparisons.index; }
void VocalEngineProcessor::copyAB()
{
    const juce::ScopedLock lock (storageLock);
    captureUndo();
    comparisons.slots[(size_t) (1 - comparisons.index)] = snapshot();
}
juce::ValueTree VocalEngineProcessor::comparisonSnapshot (int side)
{
    const juce::ScopedLock lock (storageLock);
    side = juce::jlimit (0, 1, side);
    return side == comparisons.index ? snapshot() : comparisons.slots[(size_t) side].createCopy();
}

// Stores a tree in the other side. The tree is made canonical first (so the session always
// reloads) and the overwrite is one undo step (the stored slots are part of every step).
void VocalEngineProcessor::setComparison (int side, const juce::ValueTree& tree)
{
    const juce::ScopedLock lock (storageLock);
    if (! juce::isPositiveAndBelow (side, 2) || side == comparisons.index || ! tree.isValid()) return;
    LoadLog log;
    const auto canonical = repairSnapshot (tree, Schema::v4, validPreset (tree.getProperty ("preset"), Schema::v4), log);
    if (! canonical.isValid()) return;
    captureUndo();
    comparisons.slots[(size_t) side] = canonical;
    {
        const juce::ScopedLock prep (prepareLock);
        prepareTypesIn (canonical);
    }
}
