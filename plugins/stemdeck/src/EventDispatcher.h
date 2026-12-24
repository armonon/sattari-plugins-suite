#pragma once

// EventDispatcher — A1 phase 3. The single path through which live state changes.
//
// The gate is that replaying a captured stream reproduces the performance. That can
// only hold if the live pass and the replay run the SAME code to change state. So:
//
//        UI control ─┐
//                    ├─> dispatch(e) ─> apply(e) ─> engine
//        replay ─────┘                    ▲
//                                         └── the only mutator
//
// dispatch() additionally records the event when capturing. Replay calls apply()
// directly. Nothing else may mutate the state these events own — a control that
// still pokes APVTS behind dispatch's back is invisible to capture and silently
// absent from the replay, which is exactly the divergence A1 is meant to prevent.
//
// Conversion is incremental and one group at a time: each ParamId moves here, its old
// direct-mutation path is deleted, and `ownsParam` grows. `isFullyConverted()` reports
// honestly on how far that has got rather than implying it is finished.

#include "EventStream.h"
#include "RollingIntentWindow.h"
#if JUCE_MODULE_AVAILABLE_juce_events
 #include <juce_events/juce_events.h>
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace stemdeck::events
{

class Dispatcher
{
public:
    // Applies an event to the engine. Supplied by the processor; the SAME function is
    // used live and on replay.
    using Apply = std::function<void (const Event&)>;

    explicit Dispatcher (Apply apply) : applyFn (std::move (apply)) {}

    // State that is not a parameter (a channel body's level, mute, send, a deck's seek
    // or loop...) cannot be in the block-start parameter copy. During a take, a UI move
    // on it is not applied at once: it waits here and the audio thread applies it at
    // the start of a block (applyLatched), so it too first sounds where it is stamped.
    // `prepareLatch` (message thread) says which events take this route and fills in
    // what the audio thread may not look up; `applyInBlock` must be RT-safe for them.
    // What the message thread worked out for a latched move. insert/parameter/structure
    // are for a hosted insert's move (HostGraph::InsertMove).
    struct LatchContext
    {
        int slot = -1; double bpm = 0.0, sourceRate = 0.0;
        int insert = -1, parameter = -1; std::uint32_t structure = 0;
        // A session clip launch worked out on the message thread (start, end, source
        // tempo, source rate, length in beats; loop and synced in `structure` bits 0-1).
        std::array<double, 5> values {};
    };
    using LatchApply = std::function<void (const Event&, const LatchContext&)>;
    void setBlockLatch (std::function<bool (const Event&, LatchContext&)> prepareLatch, LatchApply applyInBlock)
    {
        latchPrepare = std::move (prepareLatch);
        latchApply = std::move (applyInBlock);
    }
    // Audio thread, block start. beginLatched before the parameter copy; false (never a
    // wait) means the message thread is applying the queue, so keep the previous copy.
    // Then applyLatched with the write the copy holds: every UI move, parameter or not,
    // has one number, and a block plays exactly the moves up to its number. So "seek,
    // then Play" can never be split over two blocks.
    bool beginLatched() noexcept { return ! latchConsumer.test_and_set (std::memory_order_acquire); }
    void applyLatched (std::uint32_t uiWritesHeard) noexcept
    {
        Queued q;
        while (toAudio.pop (q, [uiWritesHeard] (const Queued& next) { return uiWritesHeard - (std::uint32_t) next.ticket < 0x80000000u; }))
            if (latchApply) latchApply (q.e, q.context);
    }
    void endLatched() noexcept { latchConsumer.clear (std::memory_order_release); }

    // ── Live path ────────────────────────────────────────────────────────────
    // Stamps the ordering fields, records if capturing, then applies. Host automation
    // can enter here on the audio thread while UI dispatches on the message thread.
    // `alreadyApplied`: the caller is a parameter listener, so the value is in place.
    void dispatch (Event e, bool alreadyApplied = false)
    {
        e.seq = nextSeq.fetch_add (1, std::memory_order_relaxed);
        if (inAudioBlock() || ! isMessageThread())
        {
            // The audio thread (inside a block, or host automation between blocks) and
            // any other worker. Never waits: the event goes into a preallocated
            // lock-free queue that the message thread drains into the take.
            // Inside a block it sounds in that block; between blocks, at the next.
            // Between blocks (host automation) it is heard by the next block whose
            // parameter copy is kept; that is resolved like a UI move, below.
            e.atSample = (inAudioBlock() ? clockSamples : soundingSamples).load (std::memory_order_relaxed);
            const auto needCopy = inAudioBlock() ? 0 : copiesKept.load (std::memory_order_acquire) + 1;
            const bool take = capturing.load (std::memory_order_acquire);
            const bool roll = ! take && rolling.load (std::memory_order_acquire);
            if ((take || roll) && ! rtQueue.push ({ e, needCopy, {}, roll }))
                droppedEvents.fetch_add (1, std::memory_order_relaxed);
            // Applying again would only rewrite the value, and looks channels up under
            // a lock this thread must not wait for.
            if (applyFn && ! alreadyApplied) applyFn (e);
            return;
        }

        // The message thread (the UI). The audio thread reads its parameters once, at
        // the start of a block (MainPluginProcessor's parameter snapshot), so a UI move
        // first sounds at the first block whose snapshot contains it. The apply runs
        // inside a seqlock: a snapshot taken while it is half-written is thrown away.
        // Each block records the newest UI write it holds (markBlock), and the event's
        // atSample is resolved to that block's start when the take is read. Until
        // 2026-12-13 UI moves were stamped at the start of the block BEFORE the one that
        // played them, so a replay played them a block early, or, for a move landing
        // while a block rendered, wherever the channel happened to read it.
        const bool outer = uiApplyDepth()++ == 0;
        if (outer)
        {
            uiSeq.store (uiSeq.load (std::memory_order_relaxed) + 1, std::memory_order_relaxed);   // odd: writing
            std::atomic_thread_fence (std::memory_order_release);
        }
        // The number this move completes at (nested: the outer move's).
        const std::uint32_t written = (uiSeq.load (std::memory_order_relaxed) | 1u) + 1u;
        LatchContext context;
        // With no audio running there is no block to wait for: apply it here and now.
        const bool latched = capturing.load (std::memory_order_relaxed) && latchPrepare && ! audioIdle()
                          && latchPrepare (e, context) && toAudio.push ({ e, written, context });
        if (! latched && applyFn) applyFn (e);
        if (outer) uiSeq.store (written, std::memory_order_release);                               // even: done
        --uiApplyDepth();
        if (! capturing.load (std::memory_order_acquire) && ! rolling.load (std::memory_order_acquire)) return;
        e.atSample = soundingSamples.load (std::memory_order_relaxed);   // provisional, resolved below
        const std::lock_guard<std::mutex> lock (recordMutex);
        if (capturing.load (std::memory_order_relaxed))
        {
            drainLocked();
            recorded.push_back (e);                         // the message thread may grow it
            pending.push_back ({ recorded.size() - 1, written, 0 });
            resolveLocked();
            return;
        }
        if (! rolling.load (std::memory_order_relaxed)) return;
        // No take: the move goes to the rolling window (see beginRolling). It was applied
        // at once above, never latched, so the app feels the same with rolling on.
        drainLocked();
        rollRecorded.push_back (e);
        rollPending.push_back ({ rollRecorded.size() - 1, written, 0 });
        resolveLocked();
        if (rollRecorded.size() > kRollBacklog) settleRollingLocked (true);   // nobody is calling service()
    }

    // Convenience for the overwhelmingly common case.
    void dispatchParam (Scope scope, ParamId id, double value,
                        GestureFlag gesture = GestureFlag::none, std::uint32_t index = 0,
                        std::uint64_t stableId = 0, bool alreadyApplied = false)
    {
        Event e;
        e.type  = EventType::param;
        e.scope = scope;
        e.param.id      = id;
        e.param.value   = value;
        e.param.gesture = gesture;
        e.param.index   = index;
        e.param.stableId = stableId;
        dispatch (std::move (e), alreadyApplied);
    }

    // ── Replay path ──────────────────────────────────────────────────────────
    // Deliberately does NOT record and does NOT re-stamp: the stream's own ordering
    // is authoritative. Replaying through dispatch() would renumber seq and make the
    // second replay differ from the first.
    void replay (const std::vector<Event>& stream)
    {
        auto sorted = stream;
        std::stable_sort (sorted.begin(), sorted.end());   // (atSample, seq) total order
        for (const auto& e : sorted)
            if (applyFn) applyFn (e);
    }

    // ── Capture control ──────────────────────────────────────────────────────
    void beginCapture()
    {
        const std::lock_guard<std::mutex> lock (recordMutex);
        Queued discard;
        while (rtQueue.pop (discard)) {}
        recorded.clear();
        pending.clear();
        // The take's clock starts again at 0 and the take itself holds every move from
        // here, so what the rolling window held is on another clock: drop it. Rolling
        // picks up again at the first addRollingKeyframe after the take.
        rollRecorded.clear();
        rollPending.clear();
        window.clear();
        droppedEvents.store (0, std::memory_order_relaxed);
        recorded.reserve (131072);
        capturing.store (true, std::memory_order_release);
    }
    void endCapture()
    {
        const std::lock_guard<std::mutex> lock (recordMutex);
        capturing.store (false, std::memory_order_release);
        drainLocked();
        resolveLocked();
        applyLatchedHere();   // nothing waiting may be lost when the take stops
    }
    bool isCapturing() const noexcept
    { return capturing.load (std::memory_order_acquire); }

    // ── Rolling capture: the moves made while NO take runs ───────────────────
    // "Keep the last two minutes" needs the moves from before anyone pressed Record.
    // With rolling on, moves dispatched outside a take are stamped exactly as in a take
    // and kept in a bounded window (RollingIntentWindow.h) instead of being thrown away.
    //
    // What rolling does NOT do is latch: during a take a UI move on non-parameter state
    // waits for a block start so its stamp is exact; outside a take it is applied at
    // once, as it always was. So a kept window can stamp such a move up to one block
    // (11.6 ms at 512 / 44.1 kHz) from where it sounded. That is the price of leaving
    // live behaviour untouched; a take is still exact.
    //
    // The owner supplies the clock (beginBlock, as in a take, but it must keep running
    // between takes) and the keyframes: the full state as events, every few seconds.
    // A window with no keyframe holds nothing.
    using RollingState = std::vector<Event>;
    struct RollingCut
    {
        bool valid = false;
        std::int64_t startSample = 0;     // on the rolling clock
        std::int64_t lengthSamples = 0;   // may be shorter than asked
        RollingState state;               // the state at sample 0 of the cut
        std::vector<Event> events;        // (atSample, seq) order, atSample from the cut's start
    };
    void beginRolling (std::int64_t horizonSamples, std::size_t maxEvents = 262144)
    {
        const std::lock_guard<std::mutex> lock (recordMutex);
        window.clear();
        window.configure (horizonSamples, maxEvents);
        rollRecorded.clear();
        rollPending.clear();
        rolling.store (true, std::memory_order_release);
    }
    void endRolling()
    {
        const std::lock_guard<std::mutex> lock (recordMutex);
        rolling.store (false, std::memory_order_release);
        drainLocked();
        rollRecorded.clear();
        rollPending.clear();
        window.clear();
    }
    bool isRolling() const noexcept
    { return rolling.load (std::memory_order_acquire); }
    // Message thread. Read the state first, then call this with the sounding clock: a
    // move the state already holds may then also be in the events after it (applying it
    // twice changes nothing), but no move can fall between the two and be lost.
    void addRollingKeyframe (std::int64_t atSample, RollingState state)
    {
        const std::lock_guard<std::mutex> lock (recordMutex);
        if (! rolling.load (std::memory_order_relaxed) || capturing.load (std::memory_order_relaxed)) return;
        drainLocked();
        resolveLocked();
        settleRollingLocked (false);
        window.addKeyframe (atSample, std::move (state));
    }
    // The last wantSamples up to now, in the shape of a take. Stamps still waiting for
    // their block are taken as they stand.
    RollingCut cutRolling (std::int64_t wantSamples)
    {
        RollingCut out;
        const std::lock_guard<std::mutex> lock (recordMutex);
        if (! rolling.load (std::memory_order_relaxed) || capturing.load (std::memory_order_relaxed)) return out;
        drainLocked();
        resolveLocked();
        settleRollingLocked (true);
        auto cut = window.cut (soundingSamples.load (std::memory_order_relaxed), wantSamples);
        if (! cut.valid) return out;
        out.valid = true;
        out.startSample = cut.startSample;
        out.lengthSamples = cut.lengthSamples;
        out.state = std::move (cut.state);
        out.events = std::move (cut.events);
        std::stable_sort (out.events.begin(), out.events.end());   // producers interleave, as in takeRecorded
        return out;
    }
    std::int64_t rollingAvailableSamples() const
    {
        const std::lock_guard<std::mutex> lock (recordMutex);
        return window.availableSamples (soundingSamples.load (std::memory_order_relaxed));
    }
    std::size_t rollingStoredEvents() const
    {
        const std::lock_guard<std::mutex> lock (recordMutex);
        return window.storedEvents() + rollRecorded.size();
    }

    // Message thread, about 30 times a second: moves queued audio-thread events into
    // the take and resolves UI stamps, so neither the queue nor the block history
    // can overflow during a long take.
    void service()
    {
        const std::lock_guard<std::mutex> lock (recordMutex);
        drainLocked();
        resolveLocked();
        settleRollingLocked (false);
        // Audio stopped with a move still waiting: apply it, so it is never stuck. It
        // sounds at the next block.
        if (audioIdle()) applyLatchedHere();
    }

    std::vector<Event> takeRecorded() const
    {
        std::vector<Event> out;
        {
            const std::lock_guard<std::mutex> lock (recordMutex);
            drainLocked();
            resolveLocked();
            out = recorded;
        }
        std::stable_sort (out.begin(), out.end());   // (atSample, seq): producers interleave
        return out;
    }

    // Recorded events [from, n) whose stamps are final, in record order, appended to
    // out; returns n. An event still waiting for its block stops the copy there, so a
    // journal never holds a stamp that could still change. For the take journal.
    // An event still waiting whose provisional stamp is before finalBefore is taken as
    // it stands: its block has long gone, so its stamp will not change before Stop.
    std::size_t copyResolvedFrom (std::size_t from, std::vector<Event>& out, bool& allResolved,
                                  std::int64_t finalBefore) const
    {
        const std::lock_guard<std::mutex> lock (recordMutex);
        drainLocked();
        resolveLocked();
        auto upTo = recorded.size();
        allResolved = true;
        for (const auto& p : pending)
            if (recorded[p.index].atSample >= finalBefore)
            {
                upTo = std::min (upTo, p.index);
                allResolved = false;
            }
        for (auto i = from; i < upTo; ++i) out.push_back (recorded[i]);
        return std::max (from, upTo);
    }

    std::size_t recordedEventCount() const
    {
        const std::lock_guard<std::mutex> lock (recordMutex);
        drainLocked();
        return recorded.size();
    }

    int getDroppedEventCount() const noexcept
    {
        return droppedEvents.load (std::memory_order_relaxed);
    }

    // The master clock position events are stamped with. The audio thread advances it;
    // the message thread reads it when stamping.
    // Take start (nothing rendered yet): both clocks are s.
    void setClockSamples (std::int64_t s) noexcept { clockSamples = s; soundingSamples = s; }
    std::int64_t getClockSamples() const noexcept { return clockSamples; }
    // The processor calls this at the top of each block: events dispatched outside the
    // block are stamped start + numSamples, where they first sound.
    void beginBlock (std::int64_t start, int numSamples) noexcept
    {
        clockSamples.store (start, std::memory_order_relaxed);
        soundingSamples.store (start + numSamples, std::memory_order_relaxed);
    }
    std::int64_t getSoundingSamples() const noexcept { return soundingSamples; }

    // ── The audio thread's side of the UI seqlock ────────────────────────────
    // Call readBegin, copy the parameters, then readValid with its result: false means
    // a UI apply overlapped the copy (discard it). Then markBlock with the newest UI
    // write the block plays (the accepted readBegin value, or the last accepted one).
    std::uint32_t readBegin() const noexcept { return uiSeq.load (std::memory_order_acquire); }
    bool readValid (std::uint32_t begin) const noexcept
    {
        std::atomic_thread_fence (std::memory_order_acquire);
        return (begin & 1u) == 0 && uiSeq.load (std::memory_order_relaxed) == begin;
    }
    // `kept`: whether this block's copy was kept (else it plays the previous one).
    // The block's start is the sounding clock, i.e. where the dispatcher says this
    // block begins (the processor's recording clock, or a test's setClockSamples).
    void markBlock (std::uint32_t uiWritesHeard, bool kept) noexcept
    {
        if (kept) copiesKept.fetch_add (1, std::memory_order_release);
        const auto n = historyCount.load (std::memory_order_relaxed);
        auto& slot = history[(size_t) (n % kHistory)];
        slot.start.store (soundingSamples.load (std::memory_order_relaxed), std::memory_order_relaxed);
        slot.heard.store (uiWritesHeard, std::memory_order_relaxed);
        slot.copy.store (copiesKept.load (std::memory_order_relaxed), std::memory_order_relaxed);
        historyCount.store (n + 1, std::memory_order_release);
    }

    // Marks the calling thread as rendering a block for as long as it lives, so its
    // dispatches keep the exact block sample. RT-safe (a thread_local bool).
    struct AudioBlockScope
    {
        explicit AudioBlockScope (Dispatcher* d) noexcept : owner (d)
        {
            inAudioBlock() = true;
            if (owner != nullptr) owner->rendering.store (true);   // seq_cst: before any read of uiSeq
        }
        ~AudioBlockScope()
        {
            inAudioBlock() = false;
            if (owner == nullptr) return;
            owner->lastBlockMs.store (juce::Time::getMillisecondCounter(), std::memory_order_relaxed);
            owner->rendering.store (false);
        }
        AudioBlockScope (const AudioBlockScope&) = delete;
        AudioBlockScope& operator= (const AudioBlockScope&) = delete;
    private:
        Dispatcher* owner;
    };
    static bool& inAudioBlock() noexcept { thread_local bool on = false; return on; }
    static bool isMessageThread() noexcept
    {
       #if JUCE_MODULE_AVAILABLE_juce_events
        return juce::MessageManager::existsAndIsCurrentThread();
       #else
        return true;   // no message loop in this build: a plain data tool, nothing realtime
       #endif
    }

    // ── Conversion progress (§11 phase 3) ────────────────────────────────────
    static bool ownsParam (ParamId id) noexcept
    {
        // ParamId is now a closed vocabulary: every member is either applied
        // directly in applyEvent or has a two-way APVTS mapping. New IDs must land
        // with that mapping in the same change; the dispatch contract exercises the
        // complete [0,count) range.
        const auto raw = static_cast<std::uint16_t> (id);
        return raw < static_cast<std::uint16_t> (ParamId::count);
    }

    static int convertedParamCount() noexcept
    {
        int n = 0;
        for (int i = 0; i < (int) ParamId::count; ++i)
            if (ownsParam ((ParamId) i)) ++n;
        return n;
    }
    static bool isFullyConverted() noexcept
    { return convertedParamCount() == (int) ParamId::count; }

private:
    Apply applyFn;
    std::atomic<std::int64_t> clockSamples { 0 };
    std::atomic<std::int64_t> soundingSamples { 0 };
    std::atomic<bool> rendering { false };
    std::atomic<std::uint32_t> lastBlockMs { 0 };
    // Message thread: no block is rendering, and none has for 200 ms (or ever).
    bool audioIdle() const noexcept
    {
        return ! rendering.load() && (historyCount.load (std::memory_order_acquire) == 0
               || juce::Time::getMillisecondCounter() - lastBlockMs.load (std::memory_order_relaxed) > 200u);
    }

    // Bounded lock-free multi-producer queue (Vyukov), preallocated: audio-thread and
    // worker events wait here for the message thread. Full = a counted drop.
    // `ticket`: the copy (rtQueue) or UI write (toAudio) a block must hold to play it.
    struct Queued { Event e; std::uint64_t ticket = 0; LatchContext context; bool rolling = false; };
    class RtQueue
    {
    public:
        RtQueue() : cells (new Cell[kCap])
        { for (std::uint64_t i = 0; i < kCap; ++i) cells[i].turn.store (i, std::memory_order_relaxed); }
        bool push (const Queued& q) noexcept
        {
            auto pos = head.load (std::memory_order_relaxed);
            for (;;)
            {
                auto& c = cells[pos & (kCap - 1)];
                const auto turn = c.turn.load (std::memory_order_acquire);
                const auto diff = (std::int64_t) turn - (std::int64_t) pos;
                if (diff == 0)
                {
                    if (head.compare_exchange_weak (pos, pos + 1, std::memory_order_relaxed)) { c.q = q; c.turn.store (pos + 1, std::memory_order_release); return true; }
                }
                else if (diff < 0) return false;
                else pos = head.load (std::memory_order_relaxed);
            }
        }
        bool pop (Queued& out) noexcept { return pop (out, [] (const Queued&) { return true; }); }
        // One consumer at a time (recordMutex / latchConsumer). Leaves the next entry if not `ready`.
        template <typename Ready> bool pop (Queued& out, Ready ready) noexcept
        {
            auto& c = cells[tail & (kCap - 1)];
            if (c.turn.load (std::memory_order_acquire) != tail + 1) return false;
            if (! ready (c.q)) return false;
            out = c.q;
            c.turn.store (tail + kCap, std::memory_order_release);
            ++tail;
            return true;
        }
    private:
        static constexpr std::uint64_t kCap = 16384;
        struct Cell { std::atomic<std::uint64_t> turn { 0 }; Queued q; };
        std::unique_ptr<Cell[]> cells;
        std::atomic<std::uint64_t> head { 0 };
        std::uint64_t tail = 0;
    };
    mutable RtQueue rtQueue;
    RtQueue toAudio;                                   // latched UI moves, for the audio thread
    std::function<bool (const Event&, LatchContext&)> latchPrepare;
    LatchApply latchApply;
    std::atomic_flag latchConsumer = ATOMIC_FLAG_INIT;
    void applyLatchedHere()
    {
        while (latchConsumer.test_and_set (std::memory_order_acquire)) std::this_thread::yield();   // the audio thread holds it for one block start
        Queued q;
        while (toAudio.pop (q))
            if (latchApply) latchApply (q.e, q.context);
        latchConsumer.clear (std::memory_order_release);
    }

    // UI seqlock and the per-block record of which UI writes each block played.
    std::atomic<std::uint32_t> uiSeq { 0 };
    static int& uiApplyDepth() noexcept { thread_local int depth = 0; return depth; }
    struct BlockMark { std::atomic<std::int64_t> start { 0 }; std::atomic<std::uint32_t> heard { 0 }; std::atomic<std::uint64_t> copy { 0 }; };
    std::atomic<std::uint64_t> copiesKept { 0 };
    static constexpr std::uint64_t kHistory = 8192;   // about 95 s of 512-sample blocks
    std::unique_ptr<BlockMark[]> history { new BlockMark[kHistory] };   // heap: keeps a Dispatcher small
    std::atomic<std::uint64_t> historyCount { 0 };
    // A UI event waits for a block that heard its write (written); an audio-thread
    // event from between blocks waits for a block that plays a later copy (needCopy).
    struct Pending { std::size_t index; std::uint32_t written; std::uint64_t needCopy; };
    mutable std::vector<Pending> pending;

    void drainLocked() const
    {
        Queued q;
        while (rtQueue.pop (q))
        {
            // Queued for the rolling window while a take has since begun: the window was
            // cleared at the take start and this move is from before it. Drop it.
            if (q.rolling && capturing.load (std::memory_order_relaxed)) continue;
            auto& list = q.rolling ? rollRecorded : recorded;
            auto& waiting = q.rolling ? rollPending : pending;
            list.push_back (q.e);
            if (q.ticket != 0) waiting.push_back ({ list.size() - 1, 0, q.ticket });
        }
    }
    // A UI event sounds at the first block that heard its write.
    void resolveLocked() const
    {
        resolveLocked (recorded, pending);
        resolveLocked (rollRecorded, rollPending);
    }
    void resolveLocked (std::vector<Event>& events, std::vector<Pending>& waiting) const
    {
        if (waiting.empty()) return;
        const auto n = historyCount.load (std::memory_order_acquire);
        const std::uint64_t first = n > kHistory - 2 ? n - (kHistory - 2) : 0;   // skip the slot being written
        std::vector<Pending> left;
        for (const auto& p : waiting)
        {
            bool found = false;
            for (auto i = first; i < n; ++i)
            {
                const auto& m = history[(size_t) (i % kHistory)];
                const bool heard = p.needCopy != 0 ? m.copy.load (std::memory_order_relaxed) >= p.needCopy
                                                   : m.heard.load (std::memory_order_relaxed) - p.written < 0x80000000u;   // >= (wrapping)
                if (heard)
                {
                    events[p.index].atSample = m.start.load (std::memory_order_relaxed);
                    found = true;
                    break;
                }
            }
            if (! found) left.push_back (p);
        }
        waiting.swap (left);
    }
    // Moves rolling events whose stamps are final into the window, in record order. An
    // event still waiting for its block holds back the ones after it. `all` (a cut, or
    // audio stopped, or a backlog nobody services) takes every stamp as it stands.
    void settleRollingLocked (bool all) const
    {
        if (rollRecorded.empty())
        {
            if (rolling.load (std::memory_order_relaxed)) window.advanceTo (soundingSamples.load (std::memory_order_relaxed));
            return;
        }
        auto upTo = rollRecorded.size();
        if (all || audioIdle()) rollPending.clear();
        else for (const auto& p : rollPending) upTo = std::min (upTo, p.index);
        for (std::size_t i = 0; i < upTo; ++i) window.push (rollRecorded[i]);
        rollRecorded.erase (rollRecorded.begin(), rollRecorded.begin() + (std::ptrdiff_t) upTo);
        for (auto& p : rollPending) p.index -= upTo;
        window.advanceTo (soundingSamples.load (std::memory_order_relaxed));
    }
    std::atomic<std::uint32_t> nextSeq { 0 };
    std::atomic<bool> capturing { false };
    std::atomic<int> droppedEvents { 0 };
    mutable std::vector<Event> recorded;
    // Rolling capture (beginRolling). Its events wait in rollRecorded until their stamps
    // are final, then move to the window. Never shares `recorded`: a finished take is
    // read from there after endCapture, while rolling may already be storing again.
    std::atomic<bool> rolling { false };
    static constexpr std::size_t kRollBacklog = 8192;
    mutable std::vector<Event> rollRecorded;
    mutable std::vector<Pending> rollPending;
    mutable stemdeck::capture::RollingIntentWindow<Event, RollingState> window;
    mutable std::mutex recordMutex;
};

} // namespace stemdeck::events
