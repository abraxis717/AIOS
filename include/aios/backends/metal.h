/* Metal devices for aios/device.h: a library of its own for macOS, libaios-metal.
 *
 * It allocates buffers, copies between them and tells when something is done. What a
 * device computes is the application's: its command buffers, watched through here
 * (docs/metal.md). Objects of Metal are passed as void *, so that plain C can use this.
 *
 * NOT VERIFIED: this has not been built with Apple's compiler and has not run on a Mac.
 * What decides is plain C and is tested with an imitation of Metal; the calls themselves
 * are in one file that only a Mac can prove right (qualification/metal). */
#ifndef AIOS_BACKENDS_METAL_H
#define AIOS_BACKENDS_METAL_H
#include "aios/device.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct aios_metal aios_metal;
/* The code of an NSError in MTLCommandBufferErrorDomain, or the negative one of any
 * other domain. A device that is removed or has shut this process out is AIOS_LOST. */
#define AIOS_METAL_ERROR(code) (-3000-(int32_t)(code))

typedef struct {
    /* Command buffers that a queue made here has at once, 0: 1024. Metal makes whoever
       asks for one more wait until one is over, so the operations of a device are fewer. */
    uint32_t commands;
    uint32_t reserved;             /* 0 */
} aios_metal_config;
/* AIOS_REFUSED: no device; why says so, in words. */
int aios_metal_create(const aios_metal_config *,aios_metal **,char *why,size_t size);
/* AIOS_BUSY while something of it is left. After the aios_devices it was attached to. */
int aios_metal_destroy(aios_metal *);
/* The table for aios_devices_attach. Its name is "metal". */
int aios_metal_backend(aios_metal *,aios_backend *);

typedef struct {
    uint64_t registry_id;          /* the same in every process, until the next start of the system */
    uint64_t working_set_bytes;    /* Metal's advice, and what is reported as the size of the memory */
    uint64_t allocated_bytes;      /* by this process, through anybody, now */
    uint64_t largest_buffer_bytes;
    uint32_t page_bytes;           /* aios_metal_import_host needs multiples of it */
    uint32_t unified,low_power,removable,headless;
    uint32_t broken;               /* 1: gone */
    uint32_t queues,allocations,submissions;     /* of the adapter's, now */
    uint32_t reserved;
} aios_metal_device;
int aios_metal_describe(aios_metal *,uint32_t device,aios_metal_device *);
/* id<MTLDevice>, for pipelines, buffers and queues of the application's. The adapter's to
 * keep. */
int aios_metal_handle(aios_metal *,uint32_t device,void **out);

/* A queue is an id<MTLCommandQueue> in word[0], also one of the application's for
 * aios_queue_adopt. Memory is an id<MTLBuffer> in word[0]. Neither is retained for the
 * application, which keeps its own as long as the runtime has them.
 *
 * Gives the fence that is over when a command buffer (id<MTLCommandBuffer>) of the
 * application's is, for aios_operation_submitted with owned 1. To be called before it is
 * committed, which the application does itself afterwards. A command buffer that is
 * watched and never committed never ends. */
int aios_metal_watch(aios_metal *,uint32_t device,void *commands,aios_native *fence);

/* A buffer made of memory that the host already has, without copying it, for
 * aios_allocation_adopt into the domain that is the system's memory. Address and size are
 * multiples of page_bytes. The memory stays the caller's, and has to be there until
 * release has been called, which lets go of the buffer only. */
int aios_metal_import_host(aios_metal *,uint32_t device,void *host,uint64_t bytes,aios_foreign_memory *);
#ifdef __cplusplus
}
#endif
#endif
