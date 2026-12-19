#include "LargeAudioBuffer.h"
#include "ChunkedAudioFile.h"
#include "Interpolation.h"
#include <algorithm>

std::shared_ptr<ChunkedAudioFile> ChunkedAudioFile::create (const juce::File& file)
{
    auto result = std::shared_ptr<ChunkedAudioFile> (new ChunkedAudioFile (file));
    if (! result->initialise())
        return {};
    result->startThread (juce::Thread::Priority::low);
    return result;
}

ChunkedAudioFile::ChunkedAudioFile (juce::File source)
    : Thread ("StemDeck long-audio cache"), file (std::move (source))
{
}

ChunkedAudioFile::~ChunkedAudioFile()
{
    signalThreadShouldExit();
    notify();
    stopThread (5000);
}

bool ChunkedAudioFile::initialise()
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr || reader->lengthInSamples <= 1 || reader->sampleRate <= 0.0)
        return false;

    sourceRate = reader->sampleRate;
    sourceLength = reader->lengthInSamples;
    channels = juce::jlimit (1, 2, (int) reader->numChannels);
    // Twelve seconds gives several seconds of read-ahead on either side while
    // keeping a four-deck, four-stem set comfortably bounded. The former 30-second
    // window multiplied into hundreds of MB once cached stems were restored.
    windowSamples = juce::jmax<juce::int64> (4096, (juce::int64) std::llround (sourceRate * 12.0));
    return loadAround (0); // prime before the deck is published
}

bool ChunkedAudioFile::loadAround (juce::int64 position)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr)
        return false;

    const auto half = windowSamples / 2;
    const auto start = juce::jlimit<juce::int64> (
        0, juce::jmax<juce::int64> (0, sourceLength - windowSamples), position - half);
    const int count = (int) juce::jmin<juce::int64> (windowSamples, sourceLength - start);

    auto next = std::make_shared<Cache>();
    next->start = start;
    stemdeck::largebuf::allocate (next->audio, next->pages, channels, juce::jmax (1, count));
    if (! reader->read (&next->audio, 0, count, start, true, true))
        return false;

    // Hold the old window on the worker before publishing the replacement.
    // It is reclaimed here after a grace period, never by the audio thread.
    if (auto old = std::atomic_load (&cache))
    {
        retiredCaches.push_back (
            { old, juce::Time::currentTimeMillis() + 2000 });
        std::atomic_store (&previousCache, std::move (old));
    }
    std::atomic_store (&cache, std::shared_ptr<const Cache> (std::move (next)));
    return true;
}

void ChunkedAudioFile::run()
{
    while (! threadShouldExit())
    {
        const auto wanted = requestedPosition.load (std::memory_order_relaxed);
        const auto current = std::atomic_load (&cache);
        const auto margin = juce::jmax<juce::int64> (64, windowSamples / 5);
        const auto end = current != nullptr
            ? current->start + current->audio.getNumSamples() : 0;
        if (current == nullptr
            || (wanted < current->start + margin && current->start > 0)
            || (wanted >= end - margin && end < sourceLength))
            loadAround (wanted);

        const auto now = juce::Time::currentTimeMillis();
        retiredCaches.erase (
            std::remove_if (
                retiredCaches.begin(), retiredCaches.end(),
                [now] (const RetiredCache& retired)
                {
                    return retired.releaseAfterMs <= now;
                }),
            retiredCaches.end());

        wait (20);
    }
}

float ChunkedAudioFile::readInterpolated (int channel, double sourcePosition) const noexcept
{
    return readInterpolated (acquireReadView (sourcePosition), channel,
                             sourcePosition);
}

ChunkedAudioFile::ReadView ChunkedAudioFile::acquireReadView (
    double sourcePosition) const noexcept
{
    const auto target = (juce::int64) std::floor (sourcePosition);
    requestedPosition.store (juce::jlimit<juce::int64> (0, juce::jmax<juce::int64> (0, sourceLength - 1), target),
                             std::memory_order_relaxed);
    const auto current = std::atomic_load (&cache);
    if (current == nullptr)
        return {};
    return { current, &current->audio, current->start };
}

void ChunkedAudioFile::waitUntilReady (double sourcePosition) noexcept
{
    const auto last = juce::jmax<juce::int64> (0, sourceLength - 1);
    const auto target = juce::jlimit<juce::int64> (0, last, (juce::int64) std::floor (sourcePosition));
    const auto from = juce::jmax<juce::int64> (0, target - (juce::int64) (sourceRate * 0.5));
    const auto to = juce::jmin<juce::int64> (sourceLength, target + (juce::int64) sourceRate);
    requestedPosition.store (target, std::memory_order_relaxed);
    for (int waited = 0; waited < 10000 && ! threadShouldExit(); ++waited)   // bounded: a dead disk cannot hang the host
    {
        const auto current = std::atomic_load (&cache);
        if (current != nullptr && current->start <= from
            && current->start + current->audio.getNumSamples() >= to) return;
        notify();
        juce::Thread::sleep (1);
    }
}

ChunkedAudioFile::ReadView ChunkedAudioFile::acquirePreviousReadView() const noexcept
{
    const auto previous = std::atomic_load (&previousCache);
    return previous ? ReadView { previous, &previous->audio, previous->start } : ReadView {};
}

float ChunkedAudioFile::readInterpolated (
    const ReadView& view, int channel, double sourcePosition) noexcept
{
    if (view.audio == nullptr || view.audio->getNumSamples() < 2)
        return 0.0f;

    const double local = sourcePosition - (double) view.start;
    const int i0 = (int) std::floor (local);
    if (i0 < 0 || i0 + 1 >= view.audio->getNumSamples())
        return 0.0f;
    const int ch = juce::jlimit (0, view.audio->getNumChannels() - 1,
                                 channel);
    const float frac = (float) (local - i0);
    // The good reader needs neighbours on both sides; near the edge of a cached window
    // it would invent them, so the last few samples fall back to a straight line.
    if (frac > 0.0f && i0 >= stemdeck::SincKernelTable::halfWidth && i0 + stemdeck::SincKernelTable::halfWidth < view.audio->getNumSamples())
        return stemdeck::readSinc (*view.audio, ch, local);
    const float a = view.audio->getSample (ch, i0);
    return a + frac * (view.audio->getSample (ch, i0 + 1) - a);
}

std::size_t ChunkedAudioFile::residentBytes() const noexcept
{
    const auto current = std::atomic_load (&cache);
    const auto previous = std::atomic_load (&previousCache);
    const auto bytes = [] (const auto& window) -> std::size_t
    {
        return window == nullptr ? 0u : (std::size_t) window->audio.getNumChannels()
            * (std::size_t) window->audio.getNumSamples() * sizeof (float);
    };
    return bytes (current) + (previous != current ? bytes (previous) : 0u);
}
