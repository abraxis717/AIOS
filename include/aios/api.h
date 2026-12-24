#ifndef AIOS_API_H
#define AIOS_API_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define AIOS_ABI_VERSION 1u
typedef enum {
    AIOS_OK = 0, AIOS_REFUSED = 1, AIOS_BUSY = 2,
    AIOS_INVALID = -1, AIOS_STALE = -2, AIOS_FOREIGN = -3,
    AIOS_OVERFLOW = -4, AIOS_NOMEM = -5, AIOS_INTERNAL = -6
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
/* This function is deterministic and has no OS calls. A single publisher owns g. */
int aios_governor_evaluate(aios_governor *g,const aios_resource_sample *sample,
                           const aios_resource_usage *usage,uint64_t now_ns,
                           aios_entitlement *out);

typedef struct aios_authority aios_authority;
typedef struct {
    uint64_t authority_id,generation,serial;
    uint32_t width,reserved;
} aios_ticket;
typedef struct {
    uint64_t publications,acquisitions,retirements,refusals,busy_refusals,
             invalid_retirements,operations;
} aios_counters;
int aios_authority_create(const aios_platform *,aios_authority **);
int aios_authority_publish(aios_authority *,const aios_entitlement *,uint64_t now_ns);
int aios_authority_acquire(aios_authority *,uint64_t now_ns,uint32_t requested,aios_ticket *);
int aios_authority_retire(aios_authority *,const aios_ticket *,uint32_t operations);
int aios_authority_snapshot(aios_authority *,aios_entitlement *,aios_counters *,uint32_t *executing);
int aios_authority_close(aios_authority *);
/* Destroy requires exclusive lifecycle ownership: never race it with callers. */
int aios_authority_destroy(aios_authority *);

typedef struct aios_registry aios_registry;
typedef struct {uint32_t slot; uint32_t generation; uint64_t registry_id;} aios_drone;
int aios_registry_create(const aios_platform *,uint32_t capacity,aios_registry **);
int aios_registry_admit(aios_registry *,uint32_t resident_limit,aios_drone *);
int aios_registry_begin(aios_registry *,aios_drone);
int aios_registry_end(aios_registry *,aios_drone);
int aios_registry_retire(aios_registry *,aios_drone);
int aios_registry_count(aios_registry *,uint32_t *);
int aios_registry_destroy(aios_registry *); /* must be empty and externally quiescent */
#ifdef __cplusplus
}
#endif
#endif
