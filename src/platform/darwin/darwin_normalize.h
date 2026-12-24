/* Conversion of raw Darwin counters. Contains no Darwin headers, so it is built
 * and tested on every OS. */
#ifndef AIOS_DARWIN_NORMALIZE_H
#define AIOS_DARWIN_NORMALIZE_H
#include "aios/api.h"
#include <stdint.h>

typedef struct {uint32_t user,system,idle,nice;} aios_darwin_ticks;

/* Conservative estimate: free pages, plus inactive pages that are file backed
   and so reclaimable without compression or swap. */
uint64_t aios_darwin_available_bytes(uint64_t free_pages,uint64_t inactive_pages,
                                     uint64_t external_pages,uint64_t page_bytes);
/* kern.memorystatus_vm_pressure_level: 1 normal, 2 warning, 4 critical. */
aios_pressure aios_darwin_pressure(int level);
/* The Mach counters are 32-bit and wrap. */
void aios_darwin_tick_delta(const aios_darwin_ticks *now,const aios_darwin_ticks *before,
                            uint64_t *busy,uint64_t *total);
#endif
