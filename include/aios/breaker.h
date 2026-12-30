/* Memory circuit breakers: the FMS says no in time, and yes again not too early.
 *
 * A breaker is CLOSED while what it watches is well. It opens at once when that falls
 * below its trip value (or rises above it, for UNMANAGED). It closes again only after it
 * has been open for min_open_ns, and after as many samples in a row as configured have
 * been beyond the clear value; in between it is RECOVERING, which refuses like OPEN.
 *
 * The breakers are part of the FMS and publish nothing of their own. What an open one does:
 *
 *   ADMISSION     no further contexts and no further reservations
 *   SOFT          the owner is asked to give memory back (aios_fms_get_demand)
 *   HARD          as WARNING pressure: no growth, fewer lanes
 *   EMERGENCY     as CRITICAL pressure: everything new is refused
 *   COMPRESSION   no compression is begun: there is no room to do it in
 *   RESTORATION   nothing is restored
 *   UNMANAGED     as ADMISSION, because of programs that are not managed here
 *   SWAP          a swap area on a device exists. The policy "no disk swap" is reported as
 *                 not satisfied; as ADMISSION only if enforce_swap is set. AIOS never
 *                 changes swap.
 *
 * Nothing here ends a process. */
#ifndef AIOS_BREAKER_H
#define AIOS_BREAKER_H
#include "aios/fms.h"
#include "aios/ledger.h"
#include "aios/physical.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AIOS_BREAKER_ADMISSION = 0,        /* watches headroom: available, less what is promised */
    AIOS_BREAKER_SOFT = 1,             /* available */
    AIOS_BREAKER_HARD = 2,             /* available */
    AIOS_BREAKER_EMERGENCY = 3,        /* available */
    AIOS_BREAKER_COMPRESSION = 4,      /* available */
    AIOS_BREAKER_RESTORATION = 5,      /* headroom */
    AIOS_BREAKER_UNMANAGED = 6,        /* memory of programs that are not managed */
    AIOS_BREAKER_SWAP = 7,             /* number of swap areas on devices */
    AIOS_BREAKER_COUNT = 8
} aios_breaker;
typedef enum {
    AIOS_BREAKER_CLOSED = 0,
    AIOS_BREAKER_OPEN = 1,
    AIOS_BREAKER_RECOVERING = 2,       /* well again, not yet for long enough */
    AIOS_BREAKER_OFF = 3               /* not configured, or its figure is unknown */
} aios_breaker_state;

typedef struct {
    uint64_t trip_bytes,clear_bytes;   /* clear on the healthy side of trip; both 0: off */
    uint64_t min_open_ns;
    uint32_t recovery_samples;         /* at least 1 */
    uint32_t reserved;
} aios_breaker_limits;
typedef struct {
    uint32_t size;                     /* sizeof(aios_breakers_config) */
    uint32_t enforce_swap;             /* 1: an open SWAP refuses admission */
    /* So many lanes are counted as possible however busy other programs keep the processors:
     * for work that needs memory more than speed, because the system lets everybody run at
     * some time. 0: busy processors alone can withdraw everything. */
    uint32_t lanes_kept;
    uint32_t reserved;
    aios_breaker_limits limit[AIOS_BREAKER_COUNT];    /* of SWAP only the times are used */
} aios_breakers_config;
/* Limits for a machine with that much usable memory. A sixteenth, between 192 MiB and
 * 2 GiB, is the emergency reserve; the others follow from it. gpu_shared_bytes is what an
 * integrated graphics device may take in addition. AIOS_INVALID: below 1 GiB. */
int aios_breakers_defaults(aios_breakers_config *,uint32_t size,uint64_t usable_bytes,uint64_t gpu_shared_bytes);

typedef struct {
    uint32_t state,streak;             /* aios_breaker_state; healthy samples in a row */
    uint64_t value;                    /* what was watched, latest */
    uint64_t since_ns;                 /* of the state */
    uint64_t trips,transitions,refusals;
} aios_breaker_status;

/* The policy as a value, without an FMS. value and known by breaker. */
typedef struct {
    aios_breakers_config config;
    aios_breaker_status at[AIOS_BREAKER_COUNT];
} aios_breakers;
int aios_breakers_init(aios_breakers *,const aios_breakers_config *);
/* One sample. Unknown figures leave a breaker as it is if it is open, and OFF otherwise. */
void aios_breakers_observe(aios_breakers *,const uint64_t value[AIOS_BREAKER_COUNT],
                           const uint32_t known[AIOS_BREAKER_COUNT],uint64_t now_ns);
int aios_breaker_refuses(const aios_breakers *,aios_breaker);
const char *aios_breaker_name(uint32_t breaker);
const char *aios_breaker_state_name(uint32_t state);

/* --- in the FMS -------------------------------------------------------------- */
/* NULL: none, as without this call. Takes effect with the next tick. */
int aios_fms_set_breakers(aios_fms *,const aios_breakers_config *);
int aios_fms_get_breakers(aios_fms *,aios_breaker_status out[AIOS_BREAKER_COUNT]);
/* What the host reports beyond the sample: swap areas, unmanaged memory. Used by the ticks
 * that follow, for as long as max_sample_age_ns. AIOS_STALE: older than the latest. */
int aios_fms_report_physical(aios_fms *,const aios_physical *);
/* The latest report, completed with what the ledger and the workloads hold now.
 * AIOS_REFUSED: there has been none. */
int aios_fms_get_physical(aios_fms *,aios_physical *);

/* Memory for one operation, by the most it needs at any moment and not by what is left of
 * it afterwards. Decided and reserved in one step, so two operations cannot both be given
 * the same room. What is reserved is an ordinary reservation of the ledger: commit it and
 * release it, or roll it back. AIOS_REFUSED: the breaker is open, there is no current
 * evidence, or not enough room.
 *
 * ADMISSION needs a publication under which memory may grow. COMPRESSION does not, because
 * it is meant for the time when that is withdrawn: it may use what is above the emergency
 * reserve. RESTORATION must leave its own trip value free. */
int aios_fms_claim(aios_fms *,aios_breaker kind,aios_memory_class,uint64_t peak_bytes,aios_reservation *);
#ifdef __cplusplus
}
#endif
#endif
