#pragma once
#include "AllocationAudit.h"
#include <cstdio>
#include <cstdlib>
#include <malloc/malloc.h>
#include <new>

namespace allocation_audit
{
template <typename Allocate, typename Dispose>
bool control (const char* name, AllocationAPI api, Allocate allocate, Dispose dispose)
{
    sattari_allocation_audit_begin();
    void* pointer = allocate();
    AllocationSnapshot result;
    sattari_allocation_audit_end (&result);
    const bool pass = pointer != nullptr && result.allocations > 0
                   && result.api[(std::size_t) api] > 0;
    std::printf ("%s positive-control %s\n", pass ? "PASS" : "FAIL", name);
    sattari_allocation_audit_print (name, &result);
    dispose (pointer);
    return pass;
}
inline bool positiveControls()
{
    bool pass = true;
    auto* zone = malloc_default_zone();
    auto release = [] (void* p) { std::free (p); };
    auto zoneRelease = [zone] (void* p) { malloc_zone_free (zone,p); };
    // Indirect C calls prevent SDK typed-allocation rewriting from changing
    // which entry point this particular positive control is meant to exercise.
#define CONTROL_C(name, api, args) \
    pass &= control (#name, AllocationAPI::api, [&] { auto* volatile fn=&::name; return (void*)fn args; }, release)
    CONTROL_C(malloc,mallocCall,(64));
    CONTROL_C(calloc,callocCall,(4,16));
    auto* p=std::malloc(64);
    CONTROL_C(realloc,reallocCall,(p,256));
    p=std::malloc(64); CONTROL_C(reallocf,reallocfCall,(p,256));
    CONTROL_C(aligned_alloc,alignedAlloc,(64,128));
    pass &= control("posix_memalign",AllocationAPI::posixMemalign,[&] {
        void* out=nullptr; auto* volatile fn=&::posix_memalign;
        return fn(&out,64,128)==0?out:nullptr; },release);
    CONTROL_C(valloc,vallocCall,(128));
#undef CONTROL_C
#define CONTROL_ZONE(name,api,args) \
    pass &= control(#name,AllocationAPI::api,[&] { auto* volatile fn=&::name; return fn args; },zoneRelease)
    CONTROL_ZONE(malloc_zone_malloc,zoneMalloc,(zone,64));
    CONTROL_ZONE(malloc_zone_calloc,zoneCalloc,(zone,4,16));
    p=malloc_zone_malloc(zone,64);CONTROL_ZONE(malloc_zone_realloc,zoneRealloc,(zone,p,256));
    CONTROL_ZONE(malloc_zone_memalign,zoneMemalign,(zone,64,128));
    CONTROL_ZONE(malloc_zone_valloc,zoneValloc,(zone,128));
#undef CONTROL_ZONE
#define CONTROL_TYPED(name,api,args) \
    pass &= control(#name,AllocationAPI::api,[&] { return ::name args; },release)
    CONTROL_TYPED(malloc_type_malloc,typedMalloc,(64,0));
    CONTROL_TYPED(malloc_type_calloc,typedCalloc,(4,16,0));
    p=std::malloc(64);CONTROL_TYPED(malloc_type_realloc,typedRealloc,(p,256,0));
    CONTROL_TYPED(malloc_type_aligned_alloc,typedAligned,(64,128,0));
    pass &= control("malloc_type_posix_memalign",AllocationAPI::typedPosix,[&] {
        void* out=nullptr;return malloc_type_posix_memalign(&out,64,128,0)==0?out:nullptr; },release);
    CONTROL_TYPED(malloc_type_valloc,typedValloc,(128,0));
#undef CONTROL_TYPED
#define CONTROL_TYPED_ZONE(name,api,args) \
    pass &= control(#name,AllocationAPI::api,[&] { return ::name args; },zoneRelease)
    CONTROL_TYPED_ZONE(malloc_type_zone_malloc,typedZoneMalloc,(zone,64,0));
    CONTROL_TYPED_ZONE(malloc_type_zone_calloc,typedZoneCalloc,(zone,4,16,0));
    p=malloc_zone_malloc(zone,64);CONTROL_TYPED_ZONE(malloc_type_zone_realloc,typedZoneRealloc,(zone,p,256,0));
    CONTROL_TYPED_ZONE(malloc_type_zone_memalign,typedZoneMemalign,(zone,64,128,0));
    CONTROL_TYPED_ZONE(malloc_type_zone_valloc,typedZoneValloc,(zone,128,0));
#undef CONTROL_TYPED_ZONE
    pass &= control("new",AllocationAPI::newCall,[] { return ::operator new(64); },[](void* q) { ::operator delete(q); });
    pass &= control("new[]",AllocationAPI::newArray,[] { return ::operator new[](64); },[](void* q) { ::operator delete[](q); });
    pass &= control("new_nothrow",AllocationAPI::newNothrow,[] { return ::operator new(64,std::nothrow); },[](void* q) { ::operator delete(q); });
    pass &= control("new[]_nothrow",AllocationAPI::newArrayNothrow,[] { return ::operator new[](64,std::nothrow); },[](void* q) { ::operator delete[](q); });
    pass &= control("new_aligned",AllocationAPI::newAligned,[] { return ::operator new(128,std::align_val_t(64)); },[](void* q) { ::operator delete(q,std::align_val_t(64)); });
    pass &= control("new[]_aligned",AllocationAPI::newArrayAligned,[] { return ::operator new[](128,std::align_val_t(64)); },[](void* q) { ::operator delete[](q,std::align_val_t(64)); });
    pass &= control("new_aligned_nothrow",AllocationAPI::newAlignedNothrow,[] { return ::operator new(128,std::align_val_t(64),std::nothrow); },[](void* q) { ::operator delete(q,std::align_val_t(64)); });
    pass &= control("new[]_aligned_nothrow",AllocationAPI::newArrayAlignedNothrow,[] { return ::operator new[](128,std::align_val_t(64),std::nothrow); },[](void* q) { ::operator delete[](q,std::align_val_t(64)); });
    return pass;
}
}
