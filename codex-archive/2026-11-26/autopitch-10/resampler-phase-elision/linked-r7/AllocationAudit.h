#pragma once
#include <cstddef>
#include <cstdint>

// Test-only macOS dyld interposition. Counts API calls, and separately counts
// outermost allocation attempts so new -> malloc -> zone calls are not summed
// as independent allocations. Only the thread which calls begin() is measured.
enum class AllocationAPI : std::size_t
{
    mallocCall, callocCall, reallocCall, reallocfCall, alignedAlloc, posixMemalign, vallocCall,
    zoneMalloc, zoneCalloc, zoneRealloc, zoneMemalign, zoneValloc,
    typedMalloc, typedCalloc, typedRealloc, typedAligned, typedPosix, typedValloc,
    typedZoneMalloc, typedZoneCalloc, typedZoneRealloc, typedZoneMemalign, typedZoneValloc,
    newCall, newArray, newNothrow, newArrayNothrow,
    newAligned, newArrayAligned, newAlignedNothrow, newArrayAlignedNothrow,
    freeCall, zoneFree, typedFree, typedZoneFree, count
};
struct AllocationSnapshot
{
    std::uint64_t api[(std::size_t) AllocationAPI::count] {};
    std::uint64_t allocations = 0, frees = 0, nonNullFrees = 0;
};
extern "C" void sattari_allocation_audit_prepare() noexcept;
extern "C" void sattari_allocation_audit_begin() noexcept;
extern "C" void sattari_allocation_audit_end (AllocationSnapshot*) noexcept;
extern "C" void sattari_allocation_audit_print (const char*, const AllocationSnapshot*) noexcept;
extern "C" void sattari_allocation_audit_print_traces() noexcept;
