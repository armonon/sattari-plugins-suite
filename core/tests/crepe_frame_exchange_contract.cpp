#include <sattari_audio_core/SattariCrepePitch.h>
#include <atomic>
#include <cstdio>
#include <thread>

using Exchange = sattari::dsp::CrepeFrameExchange;

static void publish (Exchange& exchange, std::uint64_t sequence)
{
    auto& frame = exchange.producerFrame();
    frame.generation = sequence / 127 + 1;
    frame.endSample = sequence;
    for (std::size_t i = 0; i < frame.samples.size(); ++i)
        frame.samples[i] = (float) sequence + (float) i / 2048.0f;
    exchange.publish();
}

static bool coherent (const Exchange::Frame& frame)
{
    if (frame.generation != frame.endSample / 127 + 1) return false;
    for (std::size_t i = 0; i < frame.samples.size(); ++i)
        if (frame.samples[i] != (float) frame.endSample + (float) i / 2048.0f)
            return false;
    return true;
}

int main()
{
    Exchange exchange;
    exchange.prepare();
    Exchange::Frame result;
    if (exchange.copyLatest (result)) return 1;
    publish (exchange, 1);
    if (! exchange.copyLatest (result) || ! coherent (result) || result.endSample != 1) return 1;
    for (std::uint64_t i = 2; i <= 100; ++i) publish (exchange, i);
    if (! exchange.copyLatest (result) || ! coherent (result) || result.endSample != 100) return 1;

    std::atomic<bool> ready { false }, done { false }, failed { false };
    std::atomic<int> observations { 0 };
    std::thread consumer ([&]
    {
        std::uint64_t previous = 100;
        ready.store (true, std::memory_order_release);
        do
        {
            Exchange::Frame snapshot;
            if (exchange.copyLatest (snapshot))
            {
                if (! coherent (snapshot) || snapshot.endSample < previous)
                    failed.store (true, std::memory_order_relaxed);
                previous = snapshot.endSample;
                observations.fetch_add (1, std::memory_order_relaxed);
            }
        }
        while (! done.load (std::memory_order_acquire));
    });
    while (! ready.load (std::memory_order_acquire)) std::this_thread::yield();
    for (std::uint64_t i = 101; i <= 25000; ++i) publish (exchange, i);
    done.store (true, std::memory_order_release);
    consumer.join();
    if (! exchange.copyLatest (result) || ! coherent (result) || result.endSample != 25000
        || failed.load() || observations.load() == 0) return 1;
    std::printf ("PASS: owned CREPE snapshots, latest-frame replacement, generation integrity; %d concurrent reads\n",
                 observations.load());
    return 0;
}
