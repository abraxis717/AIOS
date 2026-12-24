/* A complete runtime (authority, registry, ledger, FMS, pool) on the POSIX
   adapters with a settable clock. Execution capacity is driven the way a host
   would drive it: through resource samples given to the FMS. */
#ifndef AIOS_TEST_RIG_H
#define AIOS_TEST_RIG_H
#include "aios/fms.h"
#include "aios/ledger.h"
#include "aios/pool.h"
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
    uint32_t contexts,lanes;
    aios_drone context[RIG_CONTEXTS];
    uint64_t validity;              /* of the samples given to the FMS */
} rig;
typedef struct {
    uint32_t lanes,contexts;
    aios_pool_config pool;          /* workers 0: one per lane */
    int no_ledger;
} rig_config;

extern atomic_uint_fast64_t rig_clock;     /* the platform clock, nanoseconds */
/* Holds one clock read inside the authority: ARM it, wait until it is HELD, then
   RELEASE it. The read returns the clock as it is after the release. */
enum {RIG_GATE_OFF=0,RIG_GATE_ARM=1,RIG_GATE_HELD=2,RIG_GATE_RELEASE=3};
extern atomic_int rig_clock_gate;
extern atomic_uint rig_threads_created,rig_threads_joined;
extern atomic_int rig_fail_thread;         /* countdown; -1 off */

/* Everything but the pool, with every context resident and no execution. */
void rig_open_base(rig *,const rig_config *);
void rig_open(rig *,const rig_config *);
/* A healthy sample with cores for n lanes; n = 0 sends CRITICAL pressure. */
aios_entitlement rig_capacity(rig *,uint32_t n);
aios_entitlement rig_sample(rig *,double cores,uint64_t available,aios_pressure);
aios_task rig_task(const rig *,uint32_t context,aios_task_run,void *user);
aios_pool_stats rig_stats(rig *);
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
#endif
