#pragma once

//  Startup page residency for the plugin's own Mach-O image.
//
//  Candidate 20261204.1 (final10) missed three strict completion deadlines, each
//  on a single callback inside the first second of playback. Each missed
//  callback had a wall time far above its thread CPU time (for example 2,206 us
//  wall against 257 us CPU at 96 kHz/128), while the steady state stayed under
//  budget for about 1.4 million callbacks. The host had about 89% of its swap
//  in use at the time. The thread was waiting, not computing: it was most likely
//  paging in code that runs for the first time a few dozen callbacks after the
//  transport starts (the first analysis hop, AutoKey window and so on).
//
//  prefaultOwnImage() asks the kernel to bring the image's read-only segments
//  in ahead of time (MADV_WILLNEED), then reads one byte per page so they are
//  resident before prepareToPlay() returns. It changes no DSP state, so the
//  audio is unchanged. It cannot stop the OS from evicting pages again under
//  later memory pressure. It removes the predictable cold-start page-ins and
//  does not make playback deadlines guaranteed.
//
//  Called only from prepareToPlay (never the audio callback). It allocates
//  nothing, takes no locks and does no file I/O beyond the kernel's own page-ins.

#include <cstddef>
#include <cstdint>

#if defined(__APPLE__)
 #include <dlfcn.h>
 #include <mach-o/loader.h>
 #include <sys/mman.h>
 #include <unistd.h>
 #include <cstring>
#endif

namespace sattari::autopitch
{
struct ImagePrefaultResult
{
    bool imageFound = false;     // the Mach-O header containing the anchor was found
    int segments = 0;            // segments touched
    std::size_t bytes = 0;       // bytes covered
    std::size_t pages = 0;       // pages read
    std::uint32_t checksum = 0;  // folds every byte read, so the reads cannot be elided
};

#if defined(__APPLE__) && defined(__LP64__)
namespace detail
{
    inline bool isPrefaultSegment (const char (&name)[16]) noexcept
    {
        //  __TEXT holds the code and read-only constants (including embedded model
        //  data); __DATA_CONST holds vtables and other relocated constants. Writable
        //  __DATA is deliberately left alone: it is copy-on-write, and the processor
        //  writes its real state into heap memory during prepare anyway.
        return std::strncmp (name, SEG_TEXT, 16) == 0
            || std::strncmp (name, "__DATA_CONST", 16) == 0;
    }
}

inline ImagePrefaultResult prefaultOwnImage (const void* anchorInImage) noexcept
{
    ImagePrefaultResult result;
    Dl_info info {};
    if (anchorInImage == nullptr || dladdr (anchorInImage, &info) == 0 || info.dli_fbase == nullptr)
        return result;

    const auto* header = static_cast<const mach_header_64*> (info.dli_fbase);
    if (header->magic != MH_MAGIC_64)
        return result;

    const auto* firstCommand = reinterpret_cast<const std::uint8_t*> (header + 1);

    //  The slide is the difference between where __TEXT was linked and where the
    //  header was actually loaded. Find it first, then walk the segments again.
    std::intptr_t slide = 0;
    bool haveText = false;
    {
        const auto* cursor = firstCommand;
        for (std::uint32_t i = 0; i < header->ncmds; ++i)
        {
            const auto* command = reinterpret_cast<const load_command*> (cursor);
            if (command->cmdsize == 0) return result;
            if (command->cmd == LC_SEGMENT_64)
            {
                const auto* segment = reinterpret_cast<const segment_command_64*> (cursor);
                if (std::strncmp (segment->segname, SEG_TEXT, 16) == 0)
                {
                    slide = reinterpret_cast<std::intptr_t> (header) - (std::intptr_t) segment->vmaddr;
                    haveText = true;
                    break;
                }
            }
            cursor += command->cmdsize;
        }
    }
    if (! haveText)
        return result;

    result.imageFound = true;
    const auto pageSize = (std::uintptr_t) getpagesize();
    std::uint32_t fold = 0;

    const auto* cursor = firstCommand;
    for (std::uint32_t i = 0; i < header->ncmds; ++i)
    {
        const auto* command = reinterpret_cast<const load_command*> (cursor);
        if (command->cmdsize == 0) break;
        if (command->cmd == LC_SEGMENT_64)
        {
            const auto* segment = reinterpret_cast<const segment_command_64*> (cursor);
            //  Only file-backed bytes: vmsize can exceed filesize for zero-fill tails.
            const auto size = (std::uintptr_t) segment->filesize;
            if (detail::isPrefaultSegment (segment->segname) && size > 0
                && (segment->initprot & VM_PROT_READ) != 0)
            {
                const auto begin = (std::uintptr_t) ((std::intptr_t) segment->vmaddr + slide);
                const auto alignedBegin = begin & ~(pageSize - 1);
                const auto end = begin + size;
                (void) madvise (reinterpret_cast<void*> (alignedBegin),
                                (std::size_t) (end - alignedBegin), MADV_WILLNEED);
                for (auto page = alignedBegin; page < end; page += pageSize)
                {
                    const auto readAt = page < begin ? begin : page;
                    fold = fold * 31u + *reinterpret_cast<const volatile std::uint8_t*> (readAt);
                    ++result.pages;
                }
                result.bytes += (std::size_t) size;
                ++result.segments;
            }
        }
        cursor += command->cmdsize;
    }
    result.checksum = fold;
    return result;
}
#else
inline ImagePrefaultResult prefaultOwnImage (const void*) noexcept { return {}; }
#endif
} // namespace sattari::autopitch
