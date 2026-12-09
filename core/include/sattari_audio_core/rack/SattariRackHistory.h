#pragma once

#include <array>
#include <cstddef>
#include <vector>

// =============================================================================
//  Rack history: a bounded undo/redo stack plus scene and A/B banks.
//  Message-thread only; the owner holds its storage lock around every call.
//  Snapshot is whatever the product needs to restore a rack (Modular stores a
//  ValueTree plus shared sample payloads). Scenes and A/B slots hold a Slot type,
//  usually the rack tree alone.
// =============================================================================

namespace sattari::rack
{

template <typename Snapshot, std::size_t Depth = 40>
class UndoStack
{
public:
    void capture (Snapshot s)
    {
        undoStates.push_back (std::move (s));
        if (undoStates.size() > Depth) undoStates.erase (undoStates.begin());
        redoStates.clear();
    }
    // Records s unless it equals the newest undo state (same (newest, s) is true): a
    // repeated capture of an unchanged rack adds no empty step and keeps the redo list.
    // Returns true if a step was recorded.
    template <typename Same>
    bool captureUnlessSame (Snapshot s, Same&& same)
    {
        if (! undoStates.empty() && same (undoStates.back(), s)) return false;
        capture (std::move (s));
        return true;
    }
    bool canUndo() const noexcept { return ! undoStates.empty(); }
    bool canRedo() const noexcept { return ! redoStates.empty(); }
    void clear() { undoStates.clear(); redoStates.clear(); }
    std::size_t undoDepth() const noexcept { return undoStates.size(); }

    // take() snapshots the current state; restore (const Snapshot&) applies one.
    template <typename Take, typename Restore>
    bool undo (Take&& take, Restore&& restore)
    {
        if (undoStates.empty()) return false;
        redoStates.push_back (take());
        const auto s = undoStates.back(); undoStates.pop_back();
        restore (s);
        return true;
    }
    template <typename Take, typename Restore>
    bool redo (Take&& take, Restore&& restore)
    {
        if (redoStates.empty()) return false;
        undoStates.push_back (take());
        const auto s = redoStates.back(); redoStates.pop_back();
        restore (s);
        return true;
    }

private:
    std::vector<Snapshot> undoStates, redoStates;
};

// A bank of N stored racks with one selected. Switching stores the live rack in
// the slot being left, then restores the slot being entered.
template <typename Slot, int N>
class SnapshotBank
{
public:
    std::array<Slot, N> slots;
    int index = 0;

    // captureUndo() records history first; take() snapshots the live rack.
    template <typename CaptureUndo, typename Take, typename Restore>
    bool select (int wanted, CaptureUndo&& captureUndo, Take&& take, Restore&& restore)
    {
        if (wanted < 0 || wanted >= N || wanted == index) return false;
        captureUndo();
        slots[(size_t) index] = take();
        index = wanted;
        restore (slots[(size_t) wanted]);
        return true;
    }
    template <typename Take>
    void fill (Take&& take) { for (auto& s : slots) s = take(); }
};

} // namespace sattari::rack
