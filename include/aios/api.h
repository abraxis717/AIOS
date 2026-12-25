#ifndef AIOS_API_H
#define AIOS_API_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define AIOS_ABI_VERSION 1u

/* Ownership and lifetime
 * - Opaque handles are created by *_create, owned by the caller and released by
 *   exactly one successful *_destroy. Destroy refuses (AIOS_BUSY) while the
 *   object still has outstanding work or attachments, and must never race
 *   other calls on the same handle.
 * - aios_platform is copied by value at creation. Its context and callbacks
 *   must outlive every object created from it. A non-zero return from
 *   mutex_unlock means ownership was NOT released.
 * - All other input structs are copied; the library keeps no caller pointers.
 * - On any failure, output handles, tickets and entitlements are zeroed.
 * - AIOS_INTERNAL from acquire or admit means nothing was granted.
 * - Times are caller-supplied monotonic nanoseconds. Only a pool (aios/pool.h)
 *   reads the injected clock; everything else uses the times it is given.
 */
typedef enum {
    AIOS_OK = 0, AIOS_REFUSED = 1, AIOS_BUSY = 2,
    AIOS_INVALID = -1, AIOS_STALE = -2, AIOS_FOREIGN = -3,
    AIOS_OVERFLOW = -4, AIOS_NOMEM = -5, AIOS_INTERNAL = -6,
    AIOS_LOST = -7,                /* the device is gone, and with it what was on it */
    AIOS_EXPIRED = -8              /* not over within the time that was given to it */
} aios_status;
typedef struct aios_platform {
    void *context;
    int (*mutex_create)(void *,void **);
    int (*mutex_lock)(void *,void *);
    int (*mutex_unlock)(void *,void *);
    void (*mutex_destroy)(void *,void *);
    int (*monotonic_ns)(void *,uint64_t *);
} aios_platform;
/* POSIX adapter is OPTIONAL and confined to src/platform. */
int aios_posix_platform(aios_platform *out);

typedef enum {
    AIOS_PRESSURE_UNKNOWN=0, AIOS_PRESSURE_NORMAL=1,
    AIOS_PRESSURE_WARNING=2, AIOS_PRESSURE_CRITICAL=4
} aios_pressure;
typedef enum {
    AIOS_SAMPLE_INVALID=0, AIOS_SAMPLE_PENDING=1,
    AIOS_SAMPLE_FRESH=2, AIOS_SAMPLE_STALE=3
} aios_sample_quality;
typedef struct {
    uint64_t timestamp_ns;
    uint64_t valid_until_ns;
    uint64_t available_bytes;
    double capacity_cores;
    double external_busy_cores;
    aios_pressure pressure;
    aios_sample_quality quality;
} aios_resource_sample;
typedef struct {
    uint64_t memory_cap_bytes;
    uint64_t host_reserve_bytes;
    uint64_t state_bytes_per_drone;
    uint64_t scratch_bytes_per_lane;
    uint32_t max_drones;
    uint32_t max_lanes;
    uint32_t recovery_samples;
    double reserved_cores;
    double cores_per_lane;
    uint32_t max_batch;
} aios_governor_config;
typedef struct {
    uint64_t resident_bytes;
    uint64_t scratch_bytes;
    uint32_t drones;
    uint32_t active_lanes;
} aios_resource_usage;
typedef struct {
    uint64_t generation;
    uint64_t published_ns;
    uint64_t expires_ns;
    uint64_t memory_ceiling_bytes;
    uint32_t resident_ceiling;
    uint32_t lane_ceiling;
    uint32_t batch_ceiling;
    uint32_t permitted;
    uint32_t drain;
} aios_entitlement;
typedef struct {
    aios_governor_config config;
    aios_entitlement previous;
    uint64_t generation;
    uint64_t last_sample_timestamp_ns;
    uint32_t recovery_count;
} aios_governor;
int aios_governor_init(aios_governor *g,const aios_governor_config *cfg);
/* This function is deterministic and has no OS calls. A single publisher owns g.
 * A failed call leaves g unchanged. Missing, stale, replayed, malformed or
 * non-NORMAL samples yield a revocation (permitted=0, drain=1), returned with
 * AIOS_OK. lane_ceiling bounds total concurrent lanes, in-flight ones included.
 * Publication kinds:
 *   permitted=1 drain=0  execution and admission up to resident_ceiling
 *   permitted=0 drain=0  admission only (healthy, no resident drone to run)
 *   permitted=0 drain=1  contraction: no admission, no new execution; in-flight
 *                        work still retires and resident state is kept */
int aios_governor_evaluate(aios_governor *g,const aios_resource_sample *sample,
                           const aios_resource_usage *usage,uint64_t now_ns,
                           aios_entitlement *out);

typedef struct aios_authority aios_authority;
/* generation is that of the publication the ticket was granted under; serial is
 * unique within the authority. reserved holds the lane index: always 0 on a
 * single-lane authority. Treat a ticket as opaque and pass it back unaltered. */
typedef struct {
    uint64_t authority_id,generation,serial;
    uint32_t width,reserved;
} aios_ticket;
typedef struct {
    uint64_t publications,acquisitions,retirements,refusals,busy_refusals,
             invalid_retirements,operations;
} aios_counters;
int aios_authority_create(const aios_platform *,aios_authority **);   /* one lane */
/* An authority with lane_capacity (1..4096) execution lanes. Each outstanding
 * ticket owns one lane exclusively. acquire is AIOS_BUSY while the outstanding
 * tickets number min(lane_capacity, published lane_ceiling) or more, so a lower
 * ceiling takes effect as running lanes retire; none is invalidated. A lane
 * whose generation space is exhausted is never granted again (AIOS_OVERFLOW
 * when no other lane is left). Batch width is bounded per ticket by
 * batch_ceiling and is independent of the number of lanes. */
int aios_authority_create_lanes(const aios_platform *,uint32_t lane_capacity,aios_authority **);
/* Accepts a copy. Generations strictly increase. Revocations (permitted=0) are
 * ordered by generation alone and are never dropped for being sampled before
 * another caller's later time. A permissive publication that is older or
 * already expired is AIOS_STALE; after close it is AIOS_REFUSED. While an FMS
 * (aios/fms.h) owns the authority, direct publication is AIOS_REFUSED. */
int aios_authority_publish(aios_authority *,const aios_entitlement *,uint64_t now_ns);
int aios_authority_acquire(aios_authority *,uint64_t now_ns,uint32_t requested,aios_ticket *);
/* Retires the active ticket even after revocation, expiry or close. Any other
 * ticket (duplicate, stale, foreign, altered) is AIOS_FOREIGN. A genuine ticket
 * with operations > width is AIOS_INVALID and stays outstanding. */
int aios_authority_retire(aios_authority *,const aios_ticket *,uint32_t operations);
/* executing receives the number of outstanding tickets. */
int aios_authority_snapshot(aios_authority *,aios_entitlement *,aios_counters *,uint32_t *executing);
/* The lane an outstanding ticket owns. generation counts grants of that lane.
 * AIOS_FOREIGN for any other ticket. */
typedef struct {uint64_t generation;uint32_t index,reserved;} aios_lane;
int aios_authority_ticket_lane(aios_authority *,const aios_ticket *,aios_lane *);
typedef struct {uint32_t capacity,executing,peak,exhausted;} aios_lane_status;
int aios_authority_lanes(aios_authority *,aios_lane_status *);
int aios_authority_close(aios_authority *);
/* close stops new grants at once and returns AIOS_BUSY while a ticket is still
 * outstanding. destroy needs close, no outstanding ticket, and nothing
 * attached (destroy order: pool, FMS, registry and ledger, authority).
 * Destroy requires exclusive lifecycle ownership: never race it with callers. */
int aios_authority_destroy(aios_authority *);

/* Drone handles: AIOS_STALE once retired, AIOS_FOREIGN if not issued by this
 * registry. A slot is never reused after its generation space is exhausted. */
typedef struct aios_registry aios_registry;
typedef struct {uint32_t slot; uint32_t generation; uint64_t registry_id;} aios_drone;
int aios_registry_create(const aios_platform *,uint32_t capacity,aios_registry **);
int aios_registry_admit(aios_registry *,uint32_t resident_limit,aios_drone *);
int aios_registry_begin(aios_registry *,aios_drone);
int aios_registry_end(aios_registry *,aios_drone);
/* AIOS_BUSY while the drone is marked busy, or has unfinished pool tasks or
 * outstanding private memory in a bound ledger. */
int aios_registry_retire(aios_registry *,aios_drone);
int aios_registry_count(aios_registry *,uint32_t *);
int aios_registry_destroy(aios_registry *); /* must be empty and externally quiescent */

/* Entitled admission.
 *
 * bind ties an empty registry to one authority for the registry's lifetime
 * (bind before creating an FMS). Afterwards aios_registry_admit is AIOS_REFUSED
 * and only admit_entitled admits: the publication must be current, not draining,
 * and allow one more resident. Revocation and expiry stop admission only; they
 * never evict a drone, clear its busy mark or prevent its retirement. The busy
 * mark is ownership bookkeeping; execution rights come from tickets. */
typedef struct {uint64_t admissions,refusals,retirements;} aios_admission_counters;
int aios_registry_bind(aios_registry *,aios_authority *);
int aios_registry_admit_entitled(aios_registry *,uint64_t now_ns,aios_drone *);
int aios_registry_counters(aios_registry *,aios_admission_counters *);
#ifdef __cplusplus
}
#endif
#endif
