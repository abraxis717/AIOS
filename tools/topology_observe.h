/* What the system says about itself by other ways than the collector of aios/inventory.h,
 * so that a receipt can hold one against the other. Only reads. */
#ifndef AIOS_TOPOLOGY_OBSERVE_H
#define AIOS_TOPOLOGY_OBSERVE_H
#include <stddef.h>
#include <stdint.h>

enum {SEEN_PCI=1024,SEEN_GPUS=16,SEEN_CACHES=8};
typedef struct {const char *missing;uint64_t value;} seen_number;      /* missing: why there is none, or NULL */
typedef struct {uint32_t place,vendor,device;char driver[32];} seen_pci;
typedef struct {
    const char *evidence;          /* linux-physical, linux-virtual, linux-lima, linux-container, darwin-native, ... */
    seen_number processors,packages,cores,allowed,gpus,displays,endpoints,units;
    const char *no_pci,*no_caches,*no_gpu_models;  /* why, or NULL */
    seen_pci pci[SEEN_PCI];uint32_t pcis;
    struct {uint32_t level,type,ways,line;uint64_t bytes;} cache[SEEN_CACHES];uint32_t caches;   /* type: d, i, u */
    struct {uint32_t vendor,device;} gpu[SEEN_GPUS];uint32_t gpu_models;
} observed;
/* root: a recorded machine (Linux), or NULL. virtual_machine: 1, 0, or -1 if not known. */
void observe(observed *,const char *root,int virtual_machine);

/* The parsers, for the tests. Text need not be sane; it ends with a 0. */
void seen_cpuinfo(observed *,const char *text);
void seen_bus(observed *,const char *text);
void seen_profiler(observed *,const char *text);
#endif
