#pragma once

#include <JuceHeader.h>
#include <array>
#include "ArrangementBuilder.h"

class PerformanceRecorder
{
public:
    static constexpr int numDecks = 8;   // keep in sync with MainPluginProcessor::numDecks

    void begin (const juce::File& masterFile, double sampleRate);
    void reset();

    bool isActive() const noexcept { return active.load(); }
    double getSampleRate() const noexcept { return currentSampleRate; }
    juce::File getEventLogFile() const { return eventLogFile; }
    juce::File getArrangementFile() const { return arrangementFile; }
    int getDroppedEventCount() const noexcept { return droppedEvents.load (std::memory_order_relaxed); }
    int getEventCount() const noexcept { return eventCount.load (std::memory_order_relaxed); }

    void logEvent (int64_t sample,
                   const juce::String& type,
                   const juce::String& deck = {},
                   const juce::String& parameter = {},
                   const juce::String& value = {},
                   const juce::String& path = {},
                   const juce::String& details = {});

    // Message thread, during a take only: events logged since `from`, appended to out;
    // returns the new count. For the take journal (TakeJournal.h). Takes no lock: the
    // audio thread only try-locks to log, so a journal copy holding the lock dropped
    // its events (StemDeckAnalysisHold part J, 1-2 in 3 runs). Safe without it because
    // during a take the vector is reserved once (logEvent never grows it), entries are
    // only appended, and eventCount is published after each one is in place. begin(),
    // reset() and finishAndWrite() run on this thread, never during a copy.
    std::size_t copyEventsFrom (std::size_t from, std::vector<PerformanceEvent>& out) const
    {
        const auto count = (std::size_t) juce::jmax (0, eventCount.load (std::memory_order_acquire));
        const auto* data = events.data();
        for (auto i = from; i < count; ++i) out.push_back (data[i]);
        return juce::jmax (from, count);
    }

    juce::File finishAndWrite (int64_t endSample,
                               const juce::File& masterFile,
                               const juce::File& micFile,
                               const std::array<juce::File, numDecks>& sourceDeckFiles,
                               const std::array<juce::File, numDecks>& printedDeckFiles,
                               const std::array<juce::String, numDecks>& channelNames,
                               const std::array<juce::String, numDecks>& channelTypes,
                               const std::array<juce::int64, numDecks>& channelIds);

private:
    std::atomic<bool> active { false };
    std::atomic<int> droppedEvents { 0 };
    std::atomic<int> eventCount { 0 };
    double currentSampleRate = 44100.0;
    juce::File eventLogFile;
    juce::File arrangementFile;
    juce::File masterTargetFile;

    mutable juce::CriticalSection eventLock;
    std::vector<PerformanceEvent> events;
    ArrangementBuilder arrangementBuilder;

    static juce::File withSuffix (const juce::File& file, const juce::String& suffix, const juce::String& extension);
    static void writeJsonFile (const juce::File& file, const juce::var& json);
};
