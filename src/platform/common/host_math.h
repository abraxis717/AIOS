/* Arithmetic shared by the collectors. Pure; built and tested on every OS. */
#ifndef AIOS_HOST_MATH_H
#define AIOS_HOST_MATH_H
#include <stdint.h>
/* Cores busy over an interval, from tick deltas across `cpus` processors. */
double aios_host_busy_cores(uint64_t delta_busy,uint64_t delta_total,uint32_t cpus);
/* The part of `capacity` that others are consuming.
 *   busy      busy cores across the `cpus` processors we may run on
 *   self      this process's own cores
 *   capacity  what we may use: cpus, or less under a quota
 *   group     cores used by other processes charged to the same quota
 * Without a quota (capacity == cpus) this is busy - self. Under a quota, load
 * elsewhere only counts once it leaves fewer than `capacity` processors free. */
double aios_host_external_cores(double busy,double self,uint32_t cpus,
                                double capacity,double group);
uint64_t aios_host_sat_add(uint64_t a,uint64_t b);
uint64_t aios_host_sat_mul(uint64_t a,uint64_t b);
#endif
