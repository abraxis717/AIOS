/* Host telemetry: one portable interface, one collector per operating system
 * (src/platform/linux, src/platform/darwin). The core never calls this.
 *
 * A sample reports what the operating system says. Policy (floors, hysteresis,
 * freshness horizon) stays in the FMS. */
#ifndef AIOS_HOST_H
#define AIOS_HOST_H
#include "aios/api.h"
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
#ifdef __cplusplus
}
#endif
#endif
