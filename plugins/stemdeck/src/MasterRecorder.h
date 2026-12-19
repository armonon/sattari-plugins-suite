#pragma once

#include <JuceHeader.h>
#include <array>
#include <memory>
#include <vector>

// Standalone-first master-output recorder.
// The audio callback copies finished master blocks into a bounded, pre-allocated
// pool (no heap traffic on the audio thread), and a background thread writes WAV
// data so disk I/O never happens in processBlock.
class MasterRecorder : private juce::Thread
{
public:
    MasterRecorder();
    ~MasterRecorder() override;

    void prepare (double sampleRate, int numChannels, int blockSize = 0);
    void reset();

    bool beginRecording (const juce::File& destinationFile);
    // 32-bit float WAV instead of 24-bit. For a channel's own take files: before the
    // master limiter a channel can run over 0 dBFS, and a fixed-point file clips it
    // (until 2026-12-19 the export then played a clipped channel). Set before begin.
    void setFloatFile (bool shouldBeFloat) noexcept { floatFile = shouldBeFloat; }
    juce::File stopRecording();

    // validSamples selects the active prefix of a fixed-capacity channel buffer.
    // -1 captures the whole buffer; a short callback must not record its stale tail.
    void captureBlock (const juce::AudioBuffer<float>& masterBuffer, bool silence = false,
                       int validSamples = -1);

    bool isRecording() const noexcept { return recording.load(); }
    // Whether any sample of this take was not zero (a channel with nothing on it writes
    // only zeros; its files are dropped at the stop).
    bool heardSound() const noexcept { return heard.load (std::memory_order_relaxed); }
    // Offline (faster-than-realtime) render: when the pool is exhausted, the
    // capture WAITS for the disk thread instead of dropping the block. Dropping
    // is right in realtime — a late callback is worse than a padded hole — but
    // an offline bounce has no deadline, and dropping there punched silent
    // holes into every captured lane whenever rendering outran the disk.
    void setOfflineCapture (bool shouldWait) noexcept { offlineCapture.store (shouldWait, std::memory_order_relaxed); }
    juce::File getTargetFile() const;
    // Capture drops plus disk write/flush faults. Never interpret this as a
    // sample count: missing audio is padded to preserve timeline alignment.
    int getDroppedBlockCount() const noexcept { return droppedBlocks.load (std::memory_order_relaxed); }

private:
    friend struct MasterRecorderTestAccess;
    static constexpr int maxQueuedBlocks = 128;
    struct QueuedBlock
    {
        juce::AudioBuffer<float> audio;
        int64_t startSample = 0;
    };

    std::atomic<bool> recording { false };
    std::atomic<bool> offlineCapture { false };
    std::atomic<bool> heard { false };
    double currentSampleRate = 44100.0;
    int channels = 2;
    bool floatFile = false;
    int poolBlockSize = 0;
    juce::File targetFile { juce::String{} };

    // Pool of pre-sized buffers recycled between the audio thread (fills) and the
    // writer thread (drains + returns). Owned by blockPool for stable addresses.
    std::vector<std::unique_ptr<QueuedBlock>> blockPool;
    std::array<QueuedBlock*, maxQueuedBlocks> freeQueue {};
    std::array<QueuedBlock*, maxQueuedBlocks> pendingQueue {};
    juce::AudioBuffer<float> silenceBlock;
    std::atomic<int64_t> capturedSamples { 0 };
    int64_t writtenSamples = 0; // writer thread only while recording
    // free: writer -> audio. pending: audio -> writer. Each FIFO has exactly one
    // producer and one consumer, so AbstractFifo needs no external lock.
    juce::AbstractFifo freeFifo { maxQueuedBlocks };
    juce::AbstractFifo pendingFifo { maxQueuedBlocks };
    std::unique_ptr<juce::AudioFormatWriter> writer;
    std::atomic<int> droppedBlocks { 0 };

    void run() override;
    void closeWriter();
    void rebuildPool();
    void resetQueues() noexcept;
    bool writeSilenceUntil (int64_t sample);
    static QueuedBlock* popQueue (
        juce::AbstractFifo&, std::array<QueuedBlock*, maxQueuedBlocks>&) noexcept;
    static bool pushQueue (
        juce::AbstractFifo&, std::array<QueuedBlock*, maxQueuedBlocks>&,
        QueuedBlock*) noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MasterRecorder)
};
