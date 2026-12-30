/* A complete runtime from one configuration profile, started and stopped in the
 * documented order. A convenience on top of the other headers: everything it
 * creates can be created by hand instead. It is not a service; each instance
 * belongs to the process that opened it. */
#ifndef AIOS_INSTANCE_H
#define AIOS_INSTANCE_H
#include "aios/breaker.h"
#include "aios/context.h"
#include "aios/device.h"
#include "aios/diagnostics.h"
#include "aios/host.h"
#include "aios/session.h"
#include "aios/topology.h"
#include <stddef.h>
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

/* How the instance uses the host within those limits. Values that a profile does
 * not name keep the defaults, also for aios_instance_open. */
typedef struct {
    uint32_t size;                     /* sizeof(aios_tuning); set by the defaults */
    uint32_t pressure_events;          /* 1: listen to the kernel's memory stalls, if it offers that */
    uint64_t spin_ns;                  /* aios_pool_set_spin, and aios_async_set_spin of parts.async; 0: sleep at once */
    uint64_t idle_interval_ns;         /* between samples while nothing executes; 0: as usual */
    uint64_t watch_ns;                 /* shortest time between looks at available memory; 0: none */
    uint64_t trim_after_ns;            /* without allocations, until free pages go back; 0: never */
} aios_tuning;
void aios_tuning_defaults(aios_tuning *);
/* aios_profile_parse and aios_profile_load that take both parts. Without tuning, as
 * the shorter calls, its settings are checked and dropped. */
int aios_profile_parse_tuned(const char *text,size_t length,aios_profile *,aios_tuning *,
                             char *error,size_t error_size);
int aios_profile_load_tuned(const char *path,aios_profile *,aios_tuning *,char *error,size_t error_size);

/* What the breakers of aios/breaker.h are to know. Without them, which is the default,
 * nothing of it is used, and the host is not asked for more than before. */
typedef struct {
    uint32_t breakers;                 /* 1: with the limits for this machine, as measured */
    uint32_t refuse_disk_swap;         /* 1: no admission while a swap area on a device exists */
    uint64_t gpu_shared_bytes;         /* of the usable memory, what graphics may take */
    uint64_t usable_bytes;             /* act as if the machine had only this; 0: what it has */
    uint32_t lanes_kept;               /* as in aios_breakers_config; not in the file */
    uint32_t reserved;
} aios_memory_policy;

/* Everything that a file can say, and the only one of these that grows: at its end, and
 * size says how much of it there is. */
typedef struct {
    uint32_t size;                     /* sizeof(aios_setup); set by the defaults */
    uint32_t shared;                   /* 1: as aios_instance_open_shared; not in the file */
    aios_profile profile;
    aios_tuning tuning;
    aios_placement_config placement;   /* of the lanes, and of the arena */
    aios_memory_policy memory;
    aios_sessions_config sessions;     /* for aios_sessions_create, which the application calls:
                                          only it has the contract. The instance has none. */
} aios_setup;
#define AIOS_SETUP_FIRST offsetof(aios_setup,memory)   /* the size it had up to 0.10.0 */
/* size: sizeof(aios_setup), or an earlier one of these. AIOS_INVALID: the library is older than the header, and nothing is set. */
int aios_setup_defaults(aios_setup *,uint32_t size);
int aios_setup_parse(const char *text,size_t length,aios_setup *,char *error,size_t error_size);
int aios_setup_load(const char *path,aios_setup *,char *error,size_t error_size);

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
/* NULL: the defaults. */
int aios_instance_open_tuned(const aios_profile *,const aios_tuning *,aios_instance **);
/* With all of it. A placement that this system does not offer is no reason not to open;
 * aios_instance_get_placement tells what became of it. */
int aios_instance_open_setup(const aios_setup *,aios_instance **);
int aios_instance_get_placement(aios_instance *,aios_placement_info *);
/* The one runtime of this process, for programs whose parts do not know of each other.
 * The first call opens it with its profile; every further one gets the same instance,
 * whatever profile it brings (NULL: join only, AIOS_REFUSED if there is none).
 *
 * Instances opened with aios_instance_open know nothing of each other: each takes the
 * processor time of the whole process for its own, and grants what the profile allows
 * as if it were alone. The parts of a shared one are under one entitlement instead,
 * with one arena, one ceiling of lanes and one queue. That holds for those who open it
 * this way, through this copy of the library, and for nobody else.
 *
 * Whoever joins makes an aios_async of its own (parts.async belongs to nobody in
 * particular), and before its aios_instance_close destroys that and retires its
 * contexts. The last close ends the runtime; until then a close only counts, and the
 * instance must no longer be used by whoever has closed it. AIOS_BUSY from here: it is
 * just being ended; try again. */
int aios_instance_open_shared(const aios_profile *,const aios_tuning *,aios_instance **);
/* Until contexts may be admitted, which takes two measurements of the host.
 * AIOS_BUSY: not within the time; the host may be short of memory. */
int aios_instance_wait(aios_instance *,uint64_t timeout_ns);
int aios_instance_get(aios_instance *,aios_instance_parts *);
/* The devices of the instance. The first call makes the object, with this configuration
 * (NULL: aios_devices_defaults) and with a description of the processor if it brings none;
 * every further one gets the same, whatever it brings. An instance that is never asked has
 * none. It ends with the instance, whose close answers AIOS_BUSY while a queue, an
 * allocation, a fence or an operation is left; adapters are detached then, and what they
 * point to must last until that. */
int aios_instance_devices(aios_instance *,const aios_devices_config *,aios_devices **);
/* aios_backend_load and aios_devices_attach for those devices; the instance unloads it when
 * it ends. AIOS_REFUSED, with the reason in why, is no reason not to go on without. found
 * and why may be NULL. */
int aios_instance_load_backend(aios_instance *,const char *name,const char *options,const aios_device_limits *,
                               uint32_t *found,char *why,size_t size);
/* Closed for new work from the first call on. AIOS_BUSY while work is unfinished,
 * completions are not taken or contexts not retired: do that and call again.
 * cancel: queued work ends as cancelled instead of running first. */
int aios_instance_close(aios_instance *,int cancel);
#ifdef __cplusplus
}
#endif
#endif
