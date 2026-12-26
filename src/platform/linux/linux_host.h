/* Private to the Linux adapter. */
#ifndef AIOS_LINUX_HOST_H
#define AIOS_LINUX_HOST_H
#include "aios/host.h"
#include <stddef.h>
/* Small files of the system: 0 read, 1 absent, -1 present but unreadable or oversized
   (then with what fitted). */
int aios_linux_read(const char *dir,const char *name,char *text,size_t size);
/* From any thread: report at least WARNING for hold_ns from now. */
void aios_linux_alarm(aios_host_sampler *,uint64_t hold_ns);
#endif
