/* A complete runtime from one configuration profile, started and stopped in the
 * documented order. A convenience on top of the other headers: everything it
 * creates can be created by hand instead. It is not a service; each instance
 * belongs to the process that opened it. */
#ifndef AIOS_INSTANCE_H
#define AIOS_INSTANCE_H
#include "aios/context.h"
#include "aios/diagnostics.h"
#include "aios/host.h"
#ifdef __cplusplus
extern "C" {
#endif

/* The limits of one instance. docs/runtime-configuration.md describes the file
 * format, config/schemas/runtime.schema.json checks it. */
typedef struct {
    char name[33];                     /* also the instance's name */
    uint32_t lanes,contexts;
    uint32_t queue_capacity,deferrable_capacity,async_capacity;
    uint32_t resources,references,ports;
    uint64_t arena_bytes;
    uint64_t memory_cap_bytes;         /* all runtime-managed memory */
    uint64_t host_reserve_bytes;       /* left to everybody else */
    uint64_t scratch_bytes;            /* per lane */
    uint64_t context_bytes;            /* expected private memory per context */
    uint64_t warning_available_bytes,critical_available_bytes;   /* 0: off */
    uint64_t sample_interval_ns,sample_validity_ns;
    uint32_t recovery_samples;
    uint32_t diagnostics;              /* 1: serve snapshots */
    double reserved_cores,cores_per_lane;
} aios_profile;

void aios_profile_defaults(aios_profile *);
/* Values that are absent keep what *profile held before. On failure *profile is
 * unchanged and error (may be NULL) says what is wrong and where. AIOS_INVALID:
 * malformed or out of range. AIOS_REFUSED: the file cannot be read. */
int aios_profile_parse(const char *text,size_t length,aios_profile *,char *error,size_t error_size);
int aios_profile_load(const char *path,aios_profile *,char *error,size_t error_size);

typedef struct aios_instance aios_instance;
typedef struct {
    const aios_platform *platform;     /* these two live as long as the instance */
    const aios_thread_ops *threads;
    aios_authority *authority;
    aios_registry *registry;
    aios_ledger *ledger;
    aios_memory *memory;
    aios_directory *resources;
    aios_exchange *exchange;
    aios_fms *fms;
    aios_pool *pool;
    aios_async *async;
    aios_control *control;
    aios_diagnostics *diagnostics;     /* NULL if off or not possible */
} aios_instance_parts;

/* All or nothing, except diagnostics: without a runtime directory the instance
 * runs undiagnosed. Capacity appears with the first two samples. */
int aios_instance_open(const aios_profile *,aios_instance **);
/* Until contexts may be admitted, which takes two measurements of the host.
 * AIOS_BUSY: not within the time; the host may be short of memory. */
int aios_instance_wait(aios_instance *,uint64_t timeout_ns);
int aios_instance_get(aios_instance *,aios_instance_parts *);
/* Closed for new work from the first call on. AIOS_BUSY while work is unfinished,
 * completions are not taken or contexts not retired: do that and call again.
 * cancel: queued work ends as cancelled instead of running first. */
int aios_instance_close(aios_instance *,int cancel);
#ifdef __cplusplus
}
#endif
#endif
