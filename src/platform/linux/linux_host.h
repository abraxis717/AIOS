/* Private to the Linux adapter. */
#ifndef AIOS_LINUX_HOST_H
#define AIOS_LINUX_HOST_H
#include "aios/host.h"
/* From any thread: report at least WARNING for hold_ns from now. */
void aios_linux_alarm(aios_host_sampler *,uint64_t hold_ns);
#endif
