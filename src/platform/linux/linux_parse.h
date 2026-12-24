/* Parsers for the Linux signal files. Pure (text in, numbers out) and free of
 * locale dependence, so they are tested on every OS. Each returns 0 on success
 * and -1 if the text does not have the expected shape. */
#ifndef AIOS_LINUX_PARSE_H
#define AIOS_LINUX_PARSE_H
#include "aios/api.h"
#include <stddef.h>
#include <stdint.h>

/* "Key:   123 kB" or "key 123": the number after a whole-word key at the start
   of a line. */
int aios_linux_parse_key(const char *text,const char *key,uint64_t *out);
/* One "cpuN user nice system idle iowait irq softirq steal ..." line. */
int aios_linux_parse_cpu_line(const char *line,uint32_t *cpu,uint64_t *busy,uint64_t *total);
/* PSI file: avg10 of the "some" and "full" lines, in hundredths of a percent.
   A missing "full" line (older kernels) reads as 0. */
int aios_linux_parse_psi(const char *text,uint32_t *some_x100,uint32_t *full_x100);
aios_pressure aios_linux_psi_level(uint32_t some_x100,uint32_t full_x100);
/* "max" or a byte count. */
int aios_linux_parse_limit(const char *text,uint64_t *bytes,int *unlimited);
/* cgroup cpu.max: "max 100000" or "200000 100000". */
int aios_linux_parse_cpu_max(const char *text,double *cores,int *unlimited);
/* The unified-hierarchy path from /proc/self/cgroup ("0::/a/b"). */
int aios_linux_parse_cgroup_path(const char *text,char *out,size_t size);
#endif
