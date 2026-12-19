#include "MasterRecorder.h"

MasterRecorder::MasterRecorder()
    : Thread ("StemDeck master recorder")
{
}

MasterRecorder::~MasterRecorder()
{
    reset();
}

void MasterRecorder::prepare (double sampleRate, int numChannels, int blockSize)
{
    if (recording.load() || isThreadRunning())
        stopRecording();
    currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
    channels = juce::jmax (1, numChannels);
    if (blockSize > 0)
        poolBlockSize = blockSize;
    rebuildPool();
}

void MasterRecorder::rebuildPool()
{
    const int block = juce::jmax (1, poolBlockSize > 0 ? poolBlockSize : 2048);
    poolBlockSize = block;
    blockPool.clear();
    blockPool.reserve ((size_t) maxQueuedBlocks);
    for (int i = 0; i < maxQueuedBlocks; ++i)
    {
        auto queued = std::make_unique<QueuedBlock>();
        queued->audio.setSize (channels, block);
        blockPool.push_back (std::move (queued));
    }
    silenceBlock.setSize (channels, block);
    silenceBlock.clear();
    resetQueues();
}

MasterRecorder::QueuedBlock* MasterRecorder::popQueue (
    juce::AbstractFifo& fifo,
    std::array<QueuedBlock*, maxQueuedBlocks>& queue) noexcept
{
    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    fifo.prepareToRead (1, start1, size1, start2, size2);
    if (size1 + size2 == 0)
        return nullptr;
    const int index = size1 > 0 ? start1 : start2;
    auto* result = queue[(size_t) index];
    fifo.finishedRead (1);
    return result;
}

bool MasterRecorder::pushQueue (
    juce::AbstractFifo& fifo,
    std::array<QueuedBlock*, maxQueuedBlocks>& queue,
    QueuedBlock* block) noexcept
{
    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    fifo.prepareToWrite (1, start1, size1, start2, size2);
    if (size1 + size2 == 0)
        return false;
    queue[(size_t) (size1 > 0 ? start1 : start2)] = block;
    fifo.finishedWrite (1);
    return true;
}

void MasterRecorder::resetQueues() noexcept
{
    freeFifo.reset();
    pendingFifo.reset();
    freeQueue.fill (nullptr);
    pendingQueue.fill (nullptr);
    for (const auto& block : blockPool)
        pushQueue (freeFifo, freeQueue, block.get());
}

void MasterRecorder::reset()
{
    recording.store (false);
    notify();
    stopThread (3000);

    resetQueues();

    closeWriter();
    targetFile = juce::File (juce::String{});
    droppedBlocks.store (0);
    capturedSamples.store (0);
    writtenSamples = 0;
}

bool MasterRecorder::beginRecording (const juce::File& destinationFile)
{
    if (destinationFile.getFullPathName().isEmpty())
        return false;
    // JUCE opens existing files at EOF. Appending a second WAV header would
    // leave players reading the OLD take. Never overwrite a take implicitly.
    if (destinationFile.existsAsFile() && destinationFile.getSize() > 0)
        return false;

    reset();
    heard.store (false, std::memory_order_relaxed);

    if (blockPool.empty())
        rebuildPool();

    auto parent = destinationFile.getParentDirectory();
    if (! parent.exists() && ! parent.createDirectory())
        return false;

    juce::WavAudioFormat wav;
    auto stream = destinationFile.createOutputStream();
    if (! stream)
        return false;

    std::unique_ptr<juce::AudioFormatWriter> newWriter (wav.createWriterFor (stream.get(),
                                                                             currentSampleRate,
                                                                             (unsigned int) channels,
                                                                             floatFile ? 32 : 24,
                                                                             {},
                                                                             0));
    if (! newWriter)
        return false;   // writer creation failed: `stream` still owns it, freed on scope exit

    // The AudioFormatWriter takes ownership of the stream and deletes it in its
    // destructor. Release it from the local unique_ptr so it isn't double-freed
    // (the old code stored it in `outputStream` too → double delete → crash on stop).
    stream.release();
    writer = std::move (newWriter);
    targetFile = destinationFile;
    // Disk writers must not be background-starved by analysis/UI work, but they
    // are deliberately not real-time threads and never do I/O on the callback.
    if (! startThread (juce::Thread::Priority::high))
    {
        closeWriter();
        return false;
    }
    recording.store (true);
    return true;
}

juce::File MasterRecorder::stopRecording()
{
    recording.store (false);
    notify();
    stopThread (3000);
    closeWriter();
    return targetFile;
}

void MasterRecorder::captureBlock (const juce::AudioBuffer<float>& masterBuffer, bool silence,
                                   int validSamples)
{
    // `recording` (atomic) is the sole gate — the audio thread never touches the
    // `writer` unique_ptr, which the message thread resets in closeWriter().
    if (! recording.load())
        return;

    const int numSamples = validSamples < 0 ? masterBuffer.getNumSamples()
        : juce::jmin (validSamples, masterBuffer.getNumSamples());
    const int srcCh = masterBuffer.getNumChannels();
    if (numSamples <= 0 || srcCh <= 0)
        return;
    const auto startSample = capturedSamples.fetch_add (numSamples, std::memory_order_relaxed);
    if (! silence && ! heard.load (std::memory_order_relaxed))
        for (int c = 0; c < srcCh; ++c)
        {
            const auto* x = masterBuffer.getReadPointer (c);
            for (int i = 0; i < numSamples; ++i)
                if (x[i] != 0.0f) { heard.store (true, std::memory_order_relaxed); c = srcCh; break; }
        }

    // Device routes may deliver a larger block than requested. Split it into
    // already allocated pool slots, preserving every sample and its position.
    // Queue exhaustion is still bounded and reported; the disk thread fills the
    // missing tail with silence instead of shifting later audio earlier.
    for (int offset = 0; offset < numSamples;)
    {
        auto* dst = popQueue (freeFifo, freeQueue);
        // Offline only (see setOfflineCapture): the disk thread polls on its own
        // and returns slots; wait for one, bounded so a dead writer cannot hang
        // the render forever. Never taken on a realtime callback.
        for (int waited = 0; dst == nullptr && offlineCapture.load (std::memory_order_relaxed)
                             && recording.load() && waited < 30000; ++waited)
        {
            juce::Thread::sleep (1);
            dst = popQueue (freeFifo, freeQueue);
        }
        if (dst == nullptr)
        {
            droppedBlocks.fetch_add (1);
            return;
        }
        const int count = juce::jmin (poolBlockSize, numSamples - offset);
        dst->startSample = startSample + offset;
        dst->audio.setSize (channels, count, false, false, true);
        if (silence) dst->audio.clear();
        else for (int ch = 0; ch < channels; ++ch)
            dst->audio.copyFrom (ch, 0, masterBuffer, juce::jmin (ch, srcCh - 1), offset, count);

        // There cannot be more pending slots than the fixed pool owns. A free
        // slot guarantees pending capacity; only the disk thread returns slots
        // to freeQueue, preserving its single-producer contract.
        const bool queued = pushQueue (pendingFifo, pendingQueue, dst);
        jassert (queued);
        if (! queued)
        {
            droppedBlocks.fetch_add (1);
            return;
        }
        offset += count;
    }
    // Thread::notify() locks JUCE's WaitableEvent mutex. Never signal it from
    // the audio callback; the disk consumer polls at a queue-budgeted interval.
}

juce::File MasterRecorder::getTargetFile() const
{
    return targetFile;
}

bool MasterRecorder::writeSilenceUntil (int64_t sample)
{
    while (writtenSamples < sample && writer != nullptr)
    {
        const auto count = (int) juce::jmin ((int64_t) silenceBlock.getNumSamples(),
                                            sample - writtenSamples);
        if (! writer->writeFromAudioSampleBuffer (silenceBlock, 0, count))
        {
            droppedBlocks.fetch_add (1, std::memory_order_relaxed);
            return false;
        }
        writtenSamples += count;
    }
    return writtenSamples == sample;
}

void MasterRecorder::run()
{
    const int pollMs = juce::jlimit (1, 20, (int) (
        poolBlockSize * (double) maxQueuedBlocks * 250.0 / currentSampleRate));
    double lastCheckpointMs = juce::Time::getMillisecondCounterHiRes();
    auto drainOne = [this] () -> bool
    {
        auto* block = popQueue (pendingFifo, pendingQueue);

        if (block == nullptr)
            return false;

        if (block->audio.getNumSamples() > 0 && writer)
        {
            // A dropped queue block must never pull later audio earlier in time.
            // Fill the hole on the disk thread, leaving the original fault visible.
            if (writeSilenceUntil (block->startSample)
                && writer->writeFromAudioSampleBuffer (block->audio, 0, block->audio.getNumSamples()))
                writtenSamples += block->audio.getNumSamples();
            else
                droppedBlocks.fetch_add (1, std::memory_order_relaxed);
        }

        pushQueue (freeFifo, freeQueue, block);
        return true;
    };

    while (! threadShouldExit())
    {
        const bool wroteBlock = drainOne();
        const double now = juce::Time::getMillisecondCounterHiRes();
        // WavAudioFormatWriter normally finalises RIFF/data lengths only in its
        // destructor. Checkpointing the header on the disk thread keeps an active
        // take readable after a power loss or force-quit, with at most one second
        // of uncheckpointed tail. No file I/O touches the audio callback.
        if (writer != nullptr && now - lastCheckpointMs >= 1000.0)
        {
            if (! writer->flush()) droppedBlocks.fetch_add (1, std::memory_order_relaxed);
            lastCheckpointMs = now;
        }
        if (! wroteBlock)
            wait (pollMs);
    }

    // Flush whatever remains after stop.
    while (drainOne()) {}
    // Includes drops at the very end of a take, with no later queued block.
    writeSilenceUntil (capturedSamples.load (std::memory_order_relaxed));
    if (writer != nullptr)
        if (! writer->flush()) droppedBlocks.fetch_add (1, std::memory_order_relaxed);
}

void MasterRecorder::closeWriter()
{
    writer.reset();
}
