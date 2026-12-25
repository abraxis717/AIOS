/* NVIDIA devices for aios/device.h, through the CUDA driver interface and, for
 * measurements, the NVIDIA management library. A library of its own, libaios-cuda;
 * neither it nor AIOS is linked to anything of NVIDIA's. The driver's libraries are
 * looked for when an adapter is made, and without them there is no adapter and
 * nothing else changes.
 *
 * It allocates, copies and tells when something is done. What a device computes is
 * the application's own code, submitted with the application's own CUDA calls to a
 * stream of the runtime's or of its own (docs/cuda.md).
 *
 * Contexts. A context of CUDA belongs to one device, and calls work on the one that
 * is current in the calling thread. The adapter uses the primary context of each
 * device, which every library in a process shares, or one that the application lends.
 * It retains the primary one when it is first needed, not for looking at devices, and
 * releases it at the end. It never resets or destroys a context, and after each of its
 * calls the thread has the context current that it had before. */
#ifndef AIOS_BACKENDS_CUDA_H
#define AIOS_BACKENDS_CUDA_H
#include "aios/backend.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct aios_cuda aios_cuda;
/* What a driver call answered, as the adapter passes it on: in an aios_operation_result,
 * for instance. Out of memory is AIOS_NOMEM, a context that is broken for good AIOS_LOST. */
#define AIOS_CUDA_ERROR(result) (-1000-(int32_t)(result))

typedef struct {
    const char *driver;            /* NULL: libcuda.so.1 */
    const char *management;        /* NULL: libnvidia-ml.so.1. "": none is used */
} aios_cuda_config;
/* AIOS_REFUSED: no such library, one that is too old, a driver that does not start, or no
 * device; why says which, in words. Initialises the driver in this process, which
 * starts threads of its own; it cannot be used in a child that is forked afterwards.
 * The libraries stay loaded until the process ends. */
int aios_cuda_create(const aios_cuda_config *,aios_cuda **,char *why,size_t size);
/* AIOS_BUSY while a stream, memory or an event of the adapter is left. After the
 * aios_devices it was attached to. */
int aios_cuda_destroy(aios_cuda *);
/* The table for aios_devices_attach. Its name is "cuda". */
int aios_cuda_backend(aios_cuda *,aios_backend *);

/* Has the adapter use a CUcontext of the application's for a device from now on, instead of
 * the primary one. It has to be of that device and outlive the adapter's use of it; it is
 * never destroyed here. AIOS_BUSY: something made with the previous context is left. After
 * the context has broken this is how to go on: the device then counts as another one,
 * with a new handle after aios_devices_scan. */
int aios_cuda_lend_context(aios_cuda *,uint32_t device,void *context);

/* For the application's own calls. device: as the adapter numbers them, which is the
 * order of the driver (CUDA_VISIBLE_DEVICES applies). */
typedef struct {
    int32_t handle;                /* CUdevice */
    uint32_t compute_major,compute_minor;        /* what code it runs. Differs between devices */
    uint32_t driver_version;       /* as cuDriverGetVersion: 13050 is 13.5 */
    uint32_t measured;             /* 1: the management library knows the device */
    uint32_t lent,active;          /* a context is lent; there is one */
    uint32_t broken;               /* 1: the context no longer works */
    uint32_t streams,allocations,events;         /* of the adapter's, now */
} aios_cuda_device;
int aios_cuda_describe(aios_cuda *,uint32_t device,aios_cuda_device *);
/* The CUcontext that the streams and the memory of the adapter belong to; retains the
 * primary one if that has not happened. The adapter's to keep. */
int aios_cuda_context(aios_cuda *,uint32_t device,void **context);
/* A CUevent that is over when all is done that was submitted to the stream before: for
 * aios_operation_submitted, with owned 1. queue: as aios_queue_describe gives it. An
 * application with an event of its own may hand that over instead: word[0] is the CUevent,
 * word[1] is 0; with owned 0 it stays the application's, and has to outlive the operation. */
int aios_cuda_mark(aios_cuda *,uint32_t device,aios_native queue,aios_native *fence);
#ifdef __cplusplus
}
#endif
#endif
