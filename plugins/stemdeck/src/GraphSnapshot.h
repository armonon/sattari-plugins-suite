#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// GraphSnapshot — the immutable channel list the audio thread iterates each block.
//
// Zero-dropout add/remove (spec §3.1): the message thread
// builds a NEW snapshot (copy the vector, add/remove/reorder), then publishes it via
// an atomic pointer. A bounded audio read-side guard pins retirement without
// copying shared_ptrs (their atomic operations may use an internal mutex).
//
// Retired channels stay alive inside the old snapshot until it is released, so a
// channel removed mid-block is never destroyed while the audio thread might touch it
// and the final release happens on the publishing thread, not the audio callback.
// ─────────────────────────────────────────────────────────────────────────────

#include <JuceHeader.h>
#include <vector>
#include <memory>
#include <atomic>
#include <algorithm>
#include "Channel.h"

struct GraphSnapshot
{
    // shared_ptr<const Channel>: channels are shared between snapshots (an unchanged
    // channel isn't rebuilt on add/remove of a sibling) and outlive any snapshot that
    // still references them.
    std::vector<std::shared_ptr<Channel>> channels;
};

// Owns the published snapshot and mediates all mutation. Audio thread: readForAudio().
// Message thread: publish() with a freshly built list.
class ChannelGraph
{
public:
    ChannelGraph()
        : live (std::make_shared<GraphSnapshot>()), audioLive (live.get()) {}

    class AudioRead
    {
    public:
        explicit AudioRead (const ChannelGraph& graph) noexcept : owner (graph)
        {
            // SC ordering is intentional: either retirement observes this reader,
            // or the following pointer load observes the already-published graph.
            // No retry loop, mutex, shared ownership operation or allocation.
            owner.audioReaders.fetch_add (1);
            snapshot = owner.audioLive.load();
        }
        ~AudioRead() { owner.audioReaders.fetch_sub (1); }
        const GraphSnapshot* operator->() const noexcept { return snapshot; }
        AudioRead (const AudioRead&) = delete;
        AudioRead& operator= (const AudioRead&) = delete;
    private:
        const ChannelGraph& owner;
        const GraphSnapshot* snapshot;
    };

    AudioRead readForAudio() const noexcept { return AudioRead (*this); }

    // CONTROL THREADS ONLY. Use our own mutex, not the standard library's
    // shared_ptr lock pool (which can contend with unrelated deck publications).
    std::shared_ptr<const GraphSnapshot> current() const noexcept
    {
        const juce::ScopedLock lock (ownershipLock);
        return live;
    }

    // Single publishing/control thread. A single `previous` slot is insufficient:
    // multiple publishes during one block can leave the callback as the final
    // owner, forcing vector/channel destruction and heap frees on that thread.
    // Retain each outgoing snapshot until no reader owns it. Once exchanged out
    // of live it cannot gain a new reader through current(), so use_count == 1
    // means this control thread can safely perform the last release.
    void publish (std::shared_ptr<const GraphSnapshot> next)
    {
        if (next == nullptr) next = std::make_shared<GraphSnapshot>();
        // Allocate the retaining slot before publication, so allocation failure
        // cannot abandon an outgoing snapshot after it has been exchanged.
        retired.emplace_back();
        const auto* nextAudio = next.get();
        {
            const juce::ScopedLock lock (ownershipLock);
            retired.back() = std::move (live);
            live = std::move (next);
            audioLive.store (nextAudio);
        }
        // A reader may hold any outgoing graph. Never reclaim while audio reads
        // are active. Release happens here, on a later control-thread publish.
        if (audioReaders.load() == 0)
            retired.erase (std::remove_if (retired.begin(), retired.end(),
                [] (const auto& snapshot) { return snapshot.use_count() == 1; }), retired.end());
    }

    // MESSAGE THREAD — build the next snapshot from the current one via an editor
    // callback (add/remove/reorder), then publish it.
    void mutate (const std::function<void (std::vector<std::shared_ptr<Channel>>&)>& edit)
    {
        auto cur  = current();
        auto next = std::make_shared<GraphSnapshot>();
        next->channels = cur->channels;   // copy the shared_ptr vector (cheap)
        edit (next->channels);
        publish (std::move (next));
    }

private:
    mutable juce::CriticalSection ownershipLock; // never acquired by AudioRead
    std::shared_ptr<const GraphSnapshot> live;
    std::atomic<const GraphSnapshot*> audioLive;
    mutable std::atomic<unsigned int> audioReaders { 0 };
    static_assert (std::atomic<const GraphSnapshot*>::is_always_lock_free);
    static_assert (std::atomic<unsigned int>::is_always_lock_free);
    std::vector<std::shared_ptr<const GraphSnapshot>> retired;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ChannelGraph)
};
