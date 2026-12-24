/* Deterministic test adapter for aios_platform: a settable clock, an
   instrumented error-checking mutex and fault injection. */
#ifndef AIOS_TEST_PLATFORM_H
#define AIOS_TEST_PLATFORM_H
#include "aios/api.h"
#include <stdatomic.h>

typedef struct test_platform {
    atomic_uint_fast64_t now_ns;
    atomic_uint_fast64_t clock_reads,mutex_created,mutex_destroyed,locks;
    atomic_int held;            /* mutexes currently owned through this adapter */
    int fail_create;            /* next mutex_create fails */
    int fail_lock;              /* every lock fails */
    int fail_unlock;            /* next unlock fails and keeps ownership */
    int unlocks_before_failure; /* successful unlocks before fail_unlock acts */
    void *stuck;                /* mutex left owned by an injected unlock failure */
} test_platform;

aios_platform test_platform_init(test_platform *tp);
/* Release the mutex an injected unlock failure left owned. */
void test_platform_heal(test_platform *tp);
#endif
