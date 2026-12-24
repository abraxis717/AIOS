/* Layout of the public structs on 64-bit LP64 targets (Linux and macOS x86_64
 * share it). Changing any of these is an ABI break and needs a new
 * AIOS_ABI_VERSION. The source-compatibility witness is test_substrate.c,
 * written against the first version of the API and not modified since. */
#include "aios/api.h"
#include "aios/fms.h"
#include "aios/host.h"
#include "support/aios_test.h"
#include <stddef.h>

#define SIZE(t,n) _Static_assert(sizeof(t)==(n),"size of " #t)
#define AT(t,m,n) _Static_assert(offsetof(t,m)==(n),"offset of " #t "." #m)
#if UINTPTR_MAX==UINT64_MAX
SIZE(aios_platform,48);SIZE(aios_resource_sample,48);SIZE(aios_governor_config,72);
SIZE(aios_resource_usage,24);SIZE(aios_entitlement,56);SIZE(aios_governor,152);
SIZE(aios_ticket,32);SIZE(aios_counters,56);SIZE(aios_drone,16);
SIZE(aios_admission_counters,24);
AT(aios_platform,monotonic_ns,40);AT(aios_resource_sample,capacity_cores,24);
AT(aios_resource_sample,pressure,40);AT(aios_resource_sample,quality,44);
AT(aios_governor_config,reserved_cores,48);AT(aios_governor_config,max_batch,64);
AT(aios_entitlement,resident_ceiling,32);AT(aios_entitlement,drain,48);
AT(aios_governor,previous,72);AT(aios_governor,recovery_count,144);
AT(aios_ticket,width,24);AT(aios_drone,registry_id,8);
#endif
_Static_assert(AIOS_ABI_VERSION==1u,"ABI version");
_Static_assert(AIOS_OK==0 && AIOS_REFUSED==1 && AIOS_BUSY==2 && AIOS_INVALID==-1 &&
               AIOS_STALE==-2 && AIOS_FOREIGN==-3 && AIOS_OVERFLOW==-4 &&
               AIOS_NOMEM==-5 && AIOS_INTERNAL==-6,"status values");
_Static_assert(AIOS_PRESSURE_UNKNOWN==0 && AIOS_PRESSURE_NORMAL==1 &&
               AIOS_PRESSURE_WARNING==2 && AIOS_PRESSURE_CRITICAL==4,"pressure values");
_Static_assert(AIOS_SAMPLE_INVALID==0 && AIOS_SAMPLE_PENDING==1 &&
               AIOS_SAMPLE_FRESH==2 && AIOS_SAMPLE_STALE==3,"quality values");

int main(void) {
    /* The optional POSIX adapter fills every operation. */
    aios_platform p;
    CHECK(aios_posix_platform(&p)==AIOS_OK);
    CHECK(p.mutex_create && p.mutex_lock && p.mutex_unlock && p.mutex_destroy && p.monotonic_ns);
    CHECK(aios_posix_platform(NULL)==AIOS_INVALID);
    uint64_t a=0,b=0;
    CHECK(p.monotonic_ns(p.context,&a)==0 && p.monotonic_ns(p.context,&b)==0 && a && b>=a);
    SUITE_END("abi");
    return 0;
}
