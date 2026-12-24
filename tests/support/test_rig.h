/* A complete runtime (authority, registry, ledger, FMS, pool) on the POSIX
   adapters with a settable clock. Execution capacity is driven the way a host
   would drive it: through resource samples given to the FMS. */
#ifndef AIOS_TEST_RIG_H
#define AIOS_TEST_RIG_H
#include "aios/context.h"
#include "aios/fms.h"
#include "aios/ledger.h"
#include "aios/pool.h"
#include "aios/resource.h"
#include <stdatomic.h>

#define RIG_CONTEXTS 256
typedef struct {
    aios_platform platform;
    aios_thread_ops ops;
    aios_authority *authority;
    aios_registry *registry;
    aios_ledger *ledger;
    aios_fms *fms;
    aios_pool *pool;
    aios_memory_ops memory_ops;
    aios_memory *memory;
    aios_directory *directory;
    uint32_t contexts,lanes;
    aios_drone context[RIG_CONTEXTS];
    uint64_t validity;              /* of the samples given to the FMS */
} rig;
typedef struct {
    uint32_t lanes,contexts;
    aios_pool_config pool;          /* workers 0: one per lane */
    int no_ledger;
    aios_memory_config memory;      /* arena_bytes 0: no arena */
    uint64_t private_bytes;         /* budget of every context */
    aios_directory_config directory;/* resources 0: no directory */
} rig_config;

extern atomic_uint_fast64_t rig_clock;     /* the platform clock, nanoseconds */
extern atomic_int rig_live_clock;          /* use the real one instead */
/* Holds one clock read inside the authority: ARM it, wait until it is HELD, then
   RELEASE it. The read returns the clock as it is after the release. */
enum {RIG_GATE_OFF=0,RIG_GATE_ARM=1,RIG_GATE_HELD=2,RIG_GATE_RELEASE=3};
extern atomic_int rig_clock_gate;
extern atomic_uint rig_threads_created,rig_threads_joined;
extern atomic_int rig_fail_thread;         /* countdown; -1 off */
/* Host memory: fail the next n calls; counts of regions and of calls. */
extern atomic_int rig_fail_acquire,rig_fail_discard,rig_fail_protect;
extern atomic_int rig_regions;
extern atomic_uint rig_discards,rig_protects;

/* Everything but the pool, with every context resident and no execution. */
void rig_open_base(rig *,const rig_config *);
void rig_open(rig *,const rig_config *);
/* A healthy sample with cores for n lanes; n = 0 sends CRITICAL pressure. */
aios_entitlement rig_capacity(rig *,uint32_t n);
aios_entitlement rig_sample(rig *,double cores,uint64_t available,aios_pressure);
aios_task rig_task(const rig *,uint32_t context,aios_task_run,void *user);
aios_pool_stats rig_stats(rig *);
/* Closes for good and waits until every accepted task has finished. */
void rig_finish(rig *);
/* Destroys a closed, finished runtime and checks that nothing is left. */
void rig_shut(rig *);
void rig_shut_base(rig *);

/* Waits, failing the test after a generous limit. */
#define RIG_LIMIT_NS UINT64_C(60000000000)
void rig_wait_parked(rig *);               /* every worker is waiting */
void rig_nap(void);
#define AWAIT(condition) do { \
    unsigned long spins_=0; \
    while(!(condition)){rig_nap();MUST(++spins_<600000);} \
} while(0)
uint64_t rig_real_ns(void);
aios_ledger_class rig_class(rig *,unsigned memory_class);
/* Statistics, checked for internal consistency and against the ledger while
   nothing else is running. */
aios_memory_stats rig_memory(rig *);
aios_directory_stats rig_directory(rig *);
#endif
