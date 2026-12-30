/* Host telemetry: one portable interface, one collector per operating system
 * (src/platform/linux, src/platform/darwin). The core never calls this.
 *
 * A sample reports what the operating system says. Policy (floors, hysteresis,
 * freshness horizon) stays in the FMS. */
#ifndef AIOS_HOST_H
#define AIOS_HOST_H
#include "aios/api.h"
#include "aios/physical.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Which optional or required signals contributed to a sample. */
#define AIOS_HOST_SIGNAL_MEMORY       1u
#define AIOS_HOST_SIGNAL_CPU          2u
#define AIOS_HOST_SIGNAL_PRESSURE     4u  /* an operating-system pressure signal */
#define AIOS_HOST_SIGNAL_GROUP_MEMORY 8u  /* a memory limit below the host's */
#define AIOS_HOST_SIGNAL_GROUP_CPU   16u  /* a CPU quota below the host's */

/* Flags, for running collectors against recorded files. */
#define AIOS_HOST_IGNORE_AFFINITY 1u
#define AIOS_HOST_IGNORE_SELF_CPU 2u

typedef struct {
    uint64_t validity_ns;    /* valid_until = timestamp + validity; required */
    uint64_t min_window_ns;  /* shortest CPU measurement interval; required */
    /* Collectors that read files may be redirected; NULL selects the system
       locations. Ignored by collectors that do not read files. */
    const char *signal_root;
    const char *group_root;
    uint32_t flags;
} aios_host_config;

typedef struct aios_host_sampler aios_host_sampler;

/* POSIX mutexes plus this host's suspend-inclusive monotonic clock. Use the same
 * platform for the sampler and for acquire/admit so their times are comparable. */
int aios_host_platform(aios_platform *out);
int aios_host_sampler_create(const aios_platform *,const aios_host_config *,
                             aios_host_sampler **);
/* AIOS_OK with a sample:
 *   FRESH   memory and CPU were both measured;
 *   PENDING CPU needs a second reading (first call, or counters reset);
 *   INVALID a required signal could not be read.
 * AIOS_BUSY: no new measurement yet, either because the call came within
 * min_window or because the kernel's CPU counters have not advanced (macOS
 * serves cached statistics to frequent callers). No sample; keep the last one.
 * A non-NORMAL pressure signal or a broken input is still reported at once.
 * signals may be NULL. Not thread-safe: one sampler per sampling thread. */
int aios_host_sampler_sample(aios_host_sampler *,aios_resource_sample *out,
                             uint32_t *signals);
/* aios_sample_source for a control service; source is the sampler. */
int aios_host_source(void *source,aios_resource_sample *);
int aios_host_sampler_destroy(aios_host_sampler *);

/* --- physical memory (aios/physical.h) ----------------------------------------
 * What a sample leaves out: who occupies memory, swap areas and whether they write to a
 * device, compressed memory, stalls, graphics memory. Reads files; keeps nothing open. */
#define AIOS_HOST_PHYSICAL_QUICK 1u    /* only what changes and is cheap: for every sample */
typedef struct {
    uint32_t size;                     /* sizeof(aios_host_physical_config) */
    uint32_t flags;
    const char *signal_root;           /* NULL: /proc */
    const char *system_root;           /* NULL: /sys */
} aios_host_physical_config;
/* NULL: everything, of this host. AIOS_REFUSED: this host's collector cannot. */
int aios_host_physical(const aios_platform *,const aios_host_physical_config *,aios_physical *);
/* When a process was started, in units of the system: together with its number, one process
 * and no other for as long as the system runs. AIOS_STALE: there is none. */
int aios_host_process_started(int64_t pid,uint64_t *started);
/* Memory of one process: what it alone holds, and its share of what it has in common with
 * others, each page divided by the number that map it. Walks its pages: not for every second.
 * AIOS_REFUSED: not permitted, or not offered. */
int aios_host_process_memory(int64_t pid,uint64_t *proportional,uint64_t *private_bytes);

/* --- between samples --------------------------------------------------------
 * CPU use needs an interval to be measured in; available memory does not. A
 * watched sampler reports a fall below a floor at once, within min_window too,
 * with the latest CPU figures it has. It does so only when memory or the pressure
 * signal is worse than in its latest sample: an early sample never brings good
 * news, and so never counts towards recovery. */
#define AIOS_HOST_FLOORS 4
typedef struct {
    uint64_t floors[AIOS_HOST_FLOORS];  /* available bytes, in any order; 0: unused */
    /* Shortest time between two looks. The further the next floor, the longer: as
       long as it takes to use up the distance at fall_bytes_per_s (0: 8 GiB/s). */
    uint64_t min_look_ns;
    uint64_t fall_bytes_per_s;
} aios_host_watch;
/* NULL: no longer. AIOS_REFUSED: this host's collector cannot. Same thread as
 * aios_host_sampler_sample, or before it starts. */
int aios_host_sampler_watch(aios_host_sampler *,const aios_host_watch *);
/* look of aios_control_pace; source is the watched sampler. Reads memory only. */
int aios_host_look(void *source,uint64_t *next_ns);

/* The kernel's own notice that tasks are stalling for memory (Linux: a pressure
 * stall trigger). For window_ns after it the sampler reports at least WARNING;
 * then notify is called on the notifier's thread, for instance to call
 * aios_control_poke. An addition to sampling, never a replacement: without notices
 * nothing is known to be well. */
typedef struct {
    aios_host_sampler *sampler;         /* outlives the notifier */
    void (*notify)(void *user);void *user;
    uint64_t window_ns;                 /* 0.5 to 10 s; without privileges multiples of 2 s */
    uint64_t stall_ns;                  /* stalled time within a window that is worth a notice */
    const char *signal_root;            /* as in aios_host_config */
} aios_host_notifier_config;
typedef struct aios_host_notifier aios_host_notifier;
/* AIOS_REFUSED: the kernel does not offer it, or not to this process. */
int aios_host_notifier_create(const aios_host_notifier_config *,aios_host_notifier **);
/* notices: how many so far. AIOS_REFUSED: the kernel has withdrawn the trigger. */
int aios_host_notifier_status(aios_host_notifier *,uint64_t *notices);
/* Joins the thread; notify is not called afterwards. */
int aios_host_notifier_destroy(aios_host_notifier *);
#ifdef __cplusplus
}
#endif
#endif
