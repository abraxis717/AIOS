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
    AIOS_FMS_NO_HEADROOM = 9       /* no lane fits, or usage exceeds budget */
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
 * published may be NULL. */
int aios_fms_tick(aios_fms *,const aios_resource_sample *sample,
                  const aios_resource_usage *usage,uint64_t now_ns,
                  aios_entitlement *published);
int aios_fms_get_status(aios_fms *,aios_fms_status *);
/* Publishes a final revocation and releases the claim. */
int aios_fms_destroy(aios_fms *);
#ifdef __cplusplus
}
#endif
#endif
