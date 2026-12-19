#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// EditHistory — the order things were really done in, across the app.
//
// Four kinds of step exist and each keeps its own way back: an arrangement edit (a
// snapshot on the arranger's own stack), a session change (a whole project), a
// beat-grid edit (one channel's grid) and a take recorded or switched (the arrangement
// that was showing). This holds the order and the names; for all but the first it holds
// the state as well. The editor pops a step and performs it.
//
// Rule that keeps it honest: arrangement steps here match the arranger's stacks one
// for one. Whenever an old step has to go, everything older goes too, because undoing
// past a missing step would land somewhere the user never was.
// ─────────────────────────────────────────────────────────────────────────────

#include <juce_data_structures/juce_data_structures.h>
#include <utility>
#include <vector>

namespace stemdeck
{

class EditHistory
{
public:
    enum class Kind { arrangement, session, grid, take, keys };
    struct Step { Kind kind = Kind::arrangement; juce::String label; juce::ValueTree state; };
    static constexpr int kMaxSessionSteps = 24;          // each one is a whole project

    // Returns how many of the oldest arrangement steps fell off, so the arranger can
    // drop the same ones. `arrangementDepth` is the size of the arranger's undo stack.
    int push (Step s, int arrangementDepth)
    {
        undone.clear();
        done.push_back (std::move (s));
        int dropped = 0;
        while (count (Kind::arrangement) > arrangementDepth) dropThroughFirst (Kind::arrangement);
        while (count (Kind::session) > kMaxSessionSteps) dropped += dropThroughFirst (Kind::session);
        return dropped;
    }
    void dropLast() { if (! done.empty()) done.pop_back(); }
    void clear() { done.clear(); undone.clear(); }

    bool canUndo() const noexcept { return ! done.empty(); }
    bool canRedo() const noexcept { return ! undone.empty(); }
    juce::String undoLabel() const { return done.empty() ? juce::String() : done.back().label; }
    juce::String redoLabel() const { return undone.empty() ? juce::String() : undone.back().label; }
    const Step& nextUndo() const { return done.back(); }
    const Step& nextRedo() const { return undone.back(); }
    // The step changes sides; `now` is the state to come back to (empty for arrangement steps).
    void undoneWith (juce::ValueTree now) { undone.push_back ({ done.back().kind, done.back().label, std::move (now) }); done.pop_back(); }
    void redoneWith (juce::ValueTree now) { done.push_back ({ undone.back().kind, undone.back().label, std::move (now) }); undone.pop_back(); }
    int count (Kind k) const { int n = 0; for (const auto& s : done) n += s.kind == k ? 1 : 0; return n; }
    const std::vector<Step>& undoneSteps() const noexcept { return undone; }
    int size() const noexcept { return (int) done.size(); }

private:
    int dropThroughFirst (Kind k)
    {
        int arrangements = 0;
        size_t i = 0;
        for (; i < done.size(); ++i)
        {
            arrangements += done[i].kind == Kind::arrangement ? 1 : 0;
            if (done[i].kind == k) { ++i; break; }
        }
        done.erase (done.begin(), done.begin() + (long) i);
        return arrangements;
    }
    std::vector<Step> done, undone;
};

} // namespace stemdeck
