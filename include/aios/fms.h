/* FMS: resource governance policy. Portable C11, no OS dependencies.
 *
 * aios_fms_policy is a pure value: the same state and inputs give the same
 * entitlement, and copying it snapshots it. It decides freshness, classifies
 * pressure, applies headroom and recovery hysteresis, and says whether drones
 * may be admitted and whether execution may be granted. It does not schedule
 * cognition and does not enforce physical memory. */
#ifndef AIOS_FMS_H
#define AIOS_FMS_H
#include "aios/api.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    aios_governor_config governor;
    /* Freshness horizon: a sample is usable only while
       now < min(valid_until_ns, timestamp_ns + max_sample_age_ns). Required. */
    uint64_t max_sample_age_ns;
    /* Floors on available bytes that raise the classified pressure. 0 disables.
       Classification only ever raises the severity a collector reports. */
    uint64_t warning_available_bytes;
    uint64_t critical_available_bytes;
} aios_fms_config;

typedef enum {
    AIOS_FMS_NOT_EVALUATED = 0,
    AIOS_FMS_GRANTED = 1,          /* execution and admission */
    AIOS_FMS_ADMISSION_ONLY = 2,   /* healthy, but no resident drone to run */
    AIOS_FMS_RECOVERING = 3,       /* healthy, hysteresis not yet satisfied */
    AIOS_FMS_NO_SAMPLE = 4,
    AIOS_FMS_UNTRUSTED_SAMPLE = 5, /* quality not FRESH, or malformed values */
    AIOS_FMS_EXPIRED_SAMPLE = 6,
    AIOS_FMS_REPLAYED_SAMPLE = 7,
    AIOS_FMS_PRESSURE = 8,
    AIOS_FMS_NO_HEADROOM = 9,      /* no lane fits memory or processors, or usage exceeds budget */
    AIOS_FMS_CONTRACTED = 10,      /* graduated: a live grant continues, reduced */
    AIOS_FMS_UNAVAILABLE = 11,     /* devices only: there, but cannot be used */
    AIOS_FMS_LOST = 12             /* devices only: gone */
} aios_fms_reason;

typedef struct {
    aios_fms_reason reason;
    aios_pressure pressure;        /* classified */
    uint32_t recovery_count;
    uint32_t recovery_required;
    uint64_t generation;
    uint64_t evaluations;
    uint64_t contractions;         /* transitions from admitting to draining */
} aios_fms_status;

typedef struct {
    aios_fms_config config;
    aios_governor governor;
    uint64_t healthy_until_ns;     /* lapse of the latest healthy evidence */
    aios_fms_status status;
} aios_fms_policy;

int aios_fms_policy_init(aios_fms_policy *,const aios_fms_config *);
/* Returns AIOS_OK with a grant or a revocation in *out. On error the policy is
 * unchanged and *out is zeroed. sample may be NULL (revokes). */
int aios_fms_policy_evaluate(aios_fms_policy *,const aios_resource_sample *sample,
                             const aios_resource_usage *usage,uint64_t now_ns,
                             aios_entitlement *out);
aios_pressure aios_fms_classify(const aios_fms_config *,const aios_resource_sample *);

/* The FMS authority: the sole publisher of one C/RS authority.
 *
 * Creating it claims the authority and revokes any earlier direct publication.
 * Each tick evaluates the policy and publishes under one authority lock, and
 * commits the policy state only if the publication was accepted. Ticks may be
 * called from any thread. It must be destroyed before its authority. */
typedef struct aios_fms aios_fms;
int aios_fms_create(const aios_fms_config *,aios_authority *,aios_fms **);
/* With a registry bound to the authority, resident accounting comes from the
 * registry and usage must be NULL. Without one, usage supplies drones and
 * resident_bytes. Lane fields are always ignored: C/RS knows what is executing.
 * With a ledger bound to the authority (aios/ledger.h), byte figures come from
 * the ledger: memory promised but not yet allocated is held back from the
 * measured headroom, and shared and metadata bytes count against
 * memory_cap_bytes.
 * published may be NULL. */
int aios_fms_tick(aios_fms *,const aios_resource_sample *sample,
                  const aios_resource_usage *usage,uint64_t now_ns,
                  aios_entitlement *published);
int aios_fms_get_status(aios_fms *,aios_fms_status *);

/* Graduated pressure. Off by default: every non-NORMAL sample then revokes
 * execution at once (the strict policy). When on, a fresh WARNING sample lets a
 * grant that is still live continue with fewer lanes and no further admission:
 *   - one lane is removed when WARNING is first seen, then at most one more per
 *     step_ns of sample time, however often samples arrive;
 *   - never below floor_lanes; a floor of 0 lets contraction reach a revocation;
 *   - the reduced ceiling holds until recovery_samples consecutive healthy
 *     samples, then the full ceiling returns.
 * It never starts execution. CRITICAL, UNKNOWN, stale or missing evidence, and
 * lack of headroom, revoke exactly as in the strict policy. No context is ever
 * evicted. */
typedef struct {
    uint64_t step_ns;              /* required */
    uint32_t floor_lanes;
    uint32_t reserved;             /* 0 */
} aios_fms_graduated;
/* NULL selects the strict policy. Takes effect on the next tick. */
int aios_fms_set_graduated(aios_fms *,const aios_fms_graduated *);

/* What the FMS asks of the owning application. Polled, never pushed. */
typedef struct {
    uint32_t contracted;           /* a reduced grant is in force */
    uint32_t lane_limit;           /* its ceiling before headroom limits */
    uint64_t steps;                /* lanes removed by graduated contraction */
    /* Increases with every tick that finds memory short; reclaim_bytes is what
       that tick was missing to its warning floor (0 if only the operating
       system reports pressure). Freeing or retiring anything is the
       application's decision. */
    uint64_t reclaim_requests,reclaim_bytes;
} aios_fms_demand;
int aios_fms_get_demand(aios_fms *,aios_fms_demand *);
/* Publishes a final revocation and releases the claim. AIOS_BUSY while a control
 * service uses it. */
int aios_fms_destroy(aios_fms *);
#ifdef __cplusplus
}
#endif
#endif
