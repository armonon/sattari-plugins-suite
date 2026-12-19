#pragma once
// Large audio buffers (decoded songs, stems, print read-backs) on pages of their own.
//
// macOS malloc keeps freed large blocks dirty for reuse, and they stay in the process
// footprint: after clearing every channel the app still showed 1.2-1.5 GB of freed
// song and stem memory (StemDeckMemoryCycle, 2026-12-17). A buffer made here maps its
// own pages (mmap) and unmaps them when its owner goes, so the memory
// returns to the system at once.
//
// Use: `stemdeck::largebuf::allocate (buffer, owner, channels, samples)` instead of
// `buffer.setSize (channels, samples)`. The buffer then refers to the pages; `owner`
// keeps them alive and must live exactly as long as the buffer's data is used (keep it
// beside the buffer, in the same struct). The pages start zeroed. Small buffers, and a
// failed mapping, fall back to setSize on the heap. Never call from the audio thread.
// Copying the buffer copies its samples to the heap (ordinary AudioBuffer behaviour);
// do not std::move the buffer away from its owner.

#include <juce_audio_basics/juce_audio_basics.h>
#include <atomic>
#include <memory>

// Windows: the heap already hands blocks this large straight back to the system on
// free, so there the buffer stays an ordinary heap buffer (and windows.h stays out of
// a widely included header).
#if JUCE_MAC || JUCE_IOS || JUCE_LINUX
 #include <sys/mman.h>
 #define STEMDECK_LARGEBUF_MAPPED 1
#else
 #define STEMDECK_LARGEBUF_MAPPED 0
#endif

namespace stemdeck::largebuf
{
// Below this, malloc is fine (and its retention small).
constexpr size_t kMinBytes = 1u << 20;

// Bytes mapped here and not yet unmapped, process-wide (for soak and memory checks).
inline std::atomic<int64_t>& liveMappedBytes() noexcept { static std::atomic<int64_t> n { 0 }; return n; }

struct Pages
{
    void* base = nullptr;
    size_t bytes = 0;
    Pages() = default;
    Pages (const Pages&) = delete;
    Pages& operator= (const Pages&) = delete;
    ~Pages()
    {
        if (base == nullptr) return;
       #if STEMDECK_LARGEBUF_MAPPED
        munmap (base, bytes);
        liveMappedBytes().fetch_sub ((int64_t) bytes, std::memory_order_relaxed);
       #endif
    }
};

inline std::shared_ptr<Pages> map (size_t bytes)
{
    auto pages = std::make_shared<Pages>();
   #if STEMDECK_LARGEBUF_MAPPED
    void* p = mmap (nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    pages->base = p == MAP_FAILED ? nullptr : p;
   #else
    juce::ignoreUnused (bytes);
   #endif
    if (pages->base == nullptr) return {};
    pages->bytes = bytes;
    liveMappedBytes().fetch_add ((int64_t) bytes, std::memory_order_relaxed);
    return pages;
}

inline void allocate (juce::AudioBuffer<float>& buffer, std::shared_ptr<void>& owner, int channels, int samples)
{
    channels = juce::jmax (1, channels);
    samples = juce::jmax (1, samples);
    // Each channel starts on a 64-byte boundary.
    const size_t stride = ((size_t) samples * sizeof (float) + 63u) & ~(size_t) 63u;
    const size_t bytes = stride * (size_t) channels;
    if (bytes >= kMinBytes && channels <= 8)
    {
        if (auto pages = map (bytes))
        {
            float* channelData[8] {};
            for (int c = 0; c < channels; ++c)
                channelData[c] = reinterpret_cast<float*> (static_cast<char*> (pages->base) + stride * (size_t) c);
            buffer.setDataToReferTo (channelData, channels, samples);   // fresh pages read as zero
            owner = std::move (pages);
            return;
        }
    }
    owner.reset();
    buffer.setSize (channels, samples);
}
} // namespace stemdeck::largebuf
