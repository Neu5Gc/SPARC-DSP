#pragma once
#include "protocol.h"
#ifdef _MSC_VER
#include <intrin.h>
#endif
// Cached, naturally aligned ring cursors. MSVC interlocked intrinsics supply
// atomic publication and full barriers without a runtime library or spin lock.
// GCC/Clang use explicit acquire/release builtins for portable offline tests.
struct SparcAtomicCursor {
#ifdef _MSC_VER
    volatile long value;
    uint32_t load() const {
        return static_cast<uint32_t>(_InterlockedCompareExchange(const_cast<volatile long*>(&value),0,0));
    }
    void store(uint32_t next) { _InterlockedExchange(&value,static_cast<long>(next)); }
#else
    uint32_t value;
    uint32_t load() const { return __atomic_load_n(&value,__ATOMIC_ACQUIRE); }
    void store(uint32_t next) { __atomic_store_n(&value,next,__ATOMIC_RELEASE); }
#endif
};
static_assert(sizeof(SparcAtomicCursor)==4,"32-bit atomic cursor");
