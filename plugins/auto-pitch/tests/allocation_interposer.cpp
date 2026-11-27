#include "AllocationAudit.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <execinfo.h>
#include <malloc/malloc.h>
#include <new>
#include <pthread.h>

namespace
{
std::atomic<bool> armed { false };
std::atomic<pthread_t> measuredThread { nullptr };
AllocationSnapshot counters;
unsigned depth = 0;
bool diagnostic = false;
struct Trace { AllocationAPI api; std::size_t bytes; int size; void* frames[24]; };
Trace traces[32];
unsigned traceCount = 0;
constexpr const char* names[] {
    "malloc", "calloc", "realloc", "reallocf", "aligned_alloc", "posix_memalign", "valloc",
    "zone_malloc", "zone_calloc", "zone_realloc", "zone_memalign", "zone_valloc",
    "typed_malloc", "typed_calloc", "typed_realloc", "typed_aligned", "typed_posix", "typed_valloc",
    "typed_zone_malloc", "typed_zone_calloc", "typed_zone_realloc", "typed_zone_memalign", "typed_zone_valloc",
    "new", "new_array", "new_nothrow", "new_array_nothrow", "new_aligned", "new_array_aligned",
    "new_aligned_nothrow", "new_array_aligned_nothrow", "free", "zone_free", "typed_free", "typed_zone_free"
};
static_assert (sizeof(names)/sizeof(names[0]) == (std::size_t) AllocationAPI::count);
struct Call
{
    bool counted = false;
    Call (AllocationAPI api, std::size_t bytes) noexcept
    {
        // No TLS access: initialising dynamic TLS from an allocator hook can
        // recursively allocate before main. Unarmed hooks are one atomic read.
        if (! armed.load (std::memory_order_acquire)
            || ! pthread_equal (pthread_self(), measuredThread.load (std::memory_order_relaxed)) || diagnostic)
            return;
        counted = true;
        ++counters.api[(std::size_t) api];
        const bool freeing = api >= AllocationAPI::freeCall;
        if (depth++ == 0)
        {
            if (freeing)
            {
                ++counters.frees;
                if (bytes != 0) ++counters.nonNullFrees;
            }
            else
            {
                ++counters.allocations;
                if (traceCount < 32)
                {
                    diagnostic = true;
                    auto& trace = traces[traceCount++];
                    trace.api = api; trace.bytes = bytes;
                    trace.size = backtrace (trace.frames, 24);
                    diagnostic = false;
                }
            }
        }
    }
    ~Call() { if (counted) --depth; }
};
}

extern "C" void sattari_allocation_audit_prepare() noexcept
{
    armed.store (false, std::memory_order_release);
    void* frames[24]; (void) backtrace (frames, 24);
    (void) pthread_self();
}
extern "C" void sattari_allocation_audit_begin() noexcept
{
    armed.store (false, std::memory_order_release);
    measuredThread.store (pthread_self(), std::memory_order_relaxed);
    counters = {}; depth = 0; traceCount = 0; diagnostic = false;
    armed.store (true, std::memory_order_release);
}
extern "C" void sattari_allocation_audit_end (AllocationSnapshot* result) noexcept
{
    armed.store (false, std::memory_order_release);
    if (result != nullptr) *result = counters;
}
extern "C" void sattari_allocation_audit_print (const char* label, const AllocationSnapshot* result) noexcept
{
    std::printf ("%s allocations=%llu frees=%llu nonnull_frees=%llu", label,
                 (unsigned long long) result->allocations, (unsigned long long) result->frees,
                 (unsigned long long) result->nonNullFrees);
    for (std::size_t i=0; i<(std::size_t)AllocationAPI::count; ++i)
        std::printf (" %s=%llu", names[i], (unsigned long long)result->api[i]);
    std::printf ("\n"); std::fflush (stdout);
}
extern "C" void sattari_allocation_audit_print_traces() noexcept
{
    for (unsigned i=0; i<traceCount; ++i)
    {
        const auto& trace=traces[i];
        std::printf ("TRACE %u api=%s bytes=%zu\n",i,names[(std::size_t)trace.api],trace.bytes);
        for(int frame=0;frame<trace.size;++frame)
        {
            Dl_info info {};
            if(dladdr(trace.frames[frame],&info))
                std::printf("  %p %s %s +%llu\n",trace.frames[frame],info.dli_fname?info.dli_fname:"?",
                    info.dli_sname?info.dli_sname:"?",(unsigned long long)((std::uintptr_t)trace.frames[frame]-(std::uintptr_t)info.dli_saddr));
            else std::printf("  %p\n",trace.frames[frame]);
        }
    }
    std::fflush(stdout);
}

// Mach-O interposition pairs, following Apple's dyld __interpose mechanism.
// Calls from this interposer to the replacee retain their original binding.
#define INTERPOSE(replacement, originalPointer) \
    __attribute__((used,section("__DATA,__interpose,interposing"))) \
    static const struct { const void* replacement; const void* original; } pair_##replacement \
    { (const void*)&replacement, (const void*)(originalPointer) };
#define WRAP(ret, name, args, callargs, api, bytes) \
    static ret hook_##name args { Call c(AllocationAPI::api, bytes); return ::name callargs; } \
    INTERPOSE(hook_##name, &::name)
WRAP(void*,malloc,(std::size_t n),(n),mallocCall,n)
WRAP(void*,calloc,(std::size_t n,std::size_t s),(n,s),callocCall,n*s)
WRAP(void*,realloc,(void* p,std::size_t n),(p,n),reallocCall,n)
WRAP(void*,reallocf,(void* p,std::size_t n),(p,n),reallocfCall,n)
WRAP(void*,aligned_alloc,(std::size_t a,std::size_t n),(a,n),alignedAlloc,n)
WRAP(int,posix_memalign,(void** p,std::size_t a,std::size_t n),(p,a,n),posixMemalign,n)
WRAP(void*,valloc,(std::size_t n),(n),vallocCall,n)
WRAP(void*,malloc_zone_malloc,(malloc_zone_t* z,std::size_t n),(z,n),zoneMalloc,n)
WRAP(void*,malloc_zone_calloc,(malloc_zone_t* z,std::size_t n,std::size_t s),(z,n,s),zoneCalloc,n*s)
WRAP(void*,malloc_zone_realloc,(malloc_zone_t* z,void* p,std::size_t n),(z,p,n),zoneRealloc,n)
WRAP(void*,malloc_zone_memalign,(malloc_zone_t* z,std::size_t a,std::size_t n),(z,a,n),zoneMemalign,n)
WRAP(void*,malloc_zone_valloc,(malloc_zone_t* z,std::size_t n),(z,n),zoneValloc,n)
// Modern Apple compilers/libraries also call typed entry points. Cover them so
// an SDK allocation rewrite cannot silently bypass the C allocator counters.
WRAP(void*,malloc_type_malloc,(std::size_t n,malloc_type_id_t t),(n,t),typedMalloc,n)
WRAP(void*,malloc_type_calloc,(std::size_t n,std::size_t s,malloc_type_id_t t),(n,s,t),typedCalloc,n*s)
WRAP(void*,malloc_type_realloc,(void* p,std::size_t n,malloc_type_id_t t),(p,n,t),typedRealloc,n)
WRAP(void*,malloc_type_aligned_alloc,(std::size_t a,std::size_t n,malloc_type_id_t t),(a,n,t),typedAligned,n)
WRAP(int,malloc_type_posix_memalign,(void** p,std::size_t a,std::size_t n,malloc_type_id_t t),(p,a,n,t),typedPosix,n)
WRAP(void*,malloc_type_valloc,(std::size_t n,malloc_type_id_t t),(n,t),typedValloc,n)
WRAP(void*,malloc_type_zone_malloc,(malloc_zone_t* z,std::size_t n,malloc_type_id_t t),(z,n,t),typedZoneMalloc,n)
WRAP(void*,malloc_type_zone_calloc,(malloc_zone_t* z,std::size_t n,std::size_t s,malloc_type_id_t t),(z,n,s,t),typedZoneCalloc,n*s)
WRAP(void*,malloc_type_zone_realloc,(malloc_zone_t* z,void* p,std::size_t n,malloc_type_id_t t),(z,p,n,t),typedZoneRealloc,n)
WRAP(void*,malloc_type_zone_memalign,(malloc_zone_t* z,std::size_t a,std::size_t n,malloc_type_id_t t),(z,a,n,t),typedZoneMemalign,n)
WRAP(void*,malloc_type_zone_valloc,(malloc_zone_t* z,std::size_t n,malloc_type_id_t t),(z,n,t),typedZoneValloc,n)
WRAP(void,free,(void* p),(p),freeCall,p!=nullptr)
WRAP(void,malloc_zone_free,(malloc_zone_t* z,void* p),(z,p),zoneFree,p!=nullptr)
WRAP(void,malloc_type_free,(void* p,malloc_type_id_t t),(p,t),typedFree,p!=nullptr)
WRAP(void,malloc_type_zone_free,(malloc_zone_t* z,void* p,malloc_type_id_t t),(z,p,t),typedZoneFree,p!=nullptr)
#undef WRAP

#define NEW_WRAPPER(name,op,args,callargs,type,api) \
    static void* name args { Call c(AllocationAPI::api,n); return ::operator op callargs; } \
    INTERPOSE(name,static_cast<type>(&::operator op))
NEW_WRAPPER(hook_new,new,(std::size_t n),(n),void*(*)(std::size_t),newCall)
NEW_WRAPPER(hook_new_array,new[],(std::size_t n),(n),void*(*)(std::size_t),newArray)
NEW_WRAPPER(hook_new_nothrow,new,(std::size_t n,const std::nothrow_t& t),(n,t),void*(*)(std::size_t,const std::nothrow_t&) noexcept,newNothrow)
NEW_WRAPPER(hook_new_array_nothrow,new[],(std::size_t n,const std::nothrow_t& t),(n,t),void*(*)(std::size_t,const std::nothrow_t&) noexcept,newArrayNothrow)
NEW_WRAPPER(hook_new_aligned,new,(std::size_t n,std::align_val_t a),(n,a),void*(*)(std::size_t,std::align_val_t),newAligned)
NEW_WRAPPER(hook_new_array_aligned,new[],(std::size_t n,std::align_val_t a),(n,a),void*(*)(std::size_t,std::align_val_t),newArrayAligned)
NEW_WRAPPER(hook_new_aligned_nothrow,new,(std::size_t n,std::align_val_t a,const std::nothrow_t& t),(n,a,t),void*(*)(std::size_t,std::align_val_t,const std::nothrow_t&) noexcept,newAlignedNothrow)
NEW_WRAPPER(hook_new_array_aligned_nothrow,new[],(std::size_t n,std::align_val_t a,const std::nothrow_t& t),(n,a,t),void*(*)(std::size_t,std::align_val_t,const std::nothrow_t&) noexcept,newArrayAlignedNothrow)
