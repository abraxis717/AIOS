/* One small computation for each interface, so that aios-device-qualify can have a device
 * really compute and compare the result: x = x * 1664525 + 1013904223, rounds times, for
 * count numbers of 32 bits. It belongs to the qualification, not to an adapter. */
#ifndef AIOS_QUALIFY_KERNELS_H
#define AIOS_QUALIFY_KERNELS_H
#include "aios/backend.h"
#include <stddef.h>
#include <stdint.h>

#define KERNEL_A 1664525u
#define KERNEL_C 1013904223u
typedef struct {
    const char *backend;           /* whose table it goes with */
    /* loaded: where the functions of the adapter are, NULL if the program is linked to it.
       AIOS_REFUSED with a reason: this device or driver cannot. */
    int (*open)(const aios_backend_loaded *loaded,void *adapter,uint32_t device,uint32_t engine,void **kernel,char *why,size_t size);
    int (*submit)(void *kernel,aios_native queue,aios_native memory,uint32_t count,uint32_t rounds,aios_native *fence);
    /* What the device says the last one took, after its end; 0: it does not say. */
    uint64_t (*device_ns)(void *kernel);
    void (*close)(void *kernel);
} device_kernel;
extern const device_kernel kernel_vulkan,kernel_cuda,kernel_metal;
#endif
