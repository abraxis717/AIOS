/* Vulkan devices for aios/device.h: a library of its own, libaios-vulkan. The loader
 * (libvulkan.so.1) is looked for when an adapter is made; without it, or without a driver,
 * there is no adapter and nothing else changes. Needs Vulkan 1.1; what later versions
 * and extensions add is used where a device has it, and said in aios_vulkan_device.
 *
 * It allocates buffers, copies between them and tells when something is done. What a
 * device computes is the application's: its command buffers, submitted through here or
 * with its own calls (docs/vulkan.md). Handles of Vulkan are passed as void * and
 * uint64_t, so that this header needs none of theirs. */
#ifndef AIOS_BACKENDS_VULKAN_H
#define AIOS_BACKENDS_VULKAN_H
#include "aios/device.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct aios_vulkan aios_vulkan;
/* A VkResult as the adapter passes it on. Out of memory is AIOS_NOMEM, a lost device
 * AIOS_LOST. */
#define AIOS_VULKAN_ERROR(result) ((int32_t)(result)>-1000?(int32_t)(result)-2000:(int32_t)(result))

typedef struct {
    const char *loader;            /* NULL: libvulkan.so.1 */
    /* 1: also devices that are software, such as Mesa's lavapipe. They compute on the same
       processors as everything else, so they are left out unless asked for. */
    uint32_t software;
    uint32_t reserved;             /* 0 */
} aios_vulkan_config;
/* AIOS_REFUSED: no loader, one before 1.1, or no device; why says which, in words. This
 * loads the drivers of all devices into the process. */
int aios_vulkan_create(const aios_vulkan_config *,aios_vulkan **,char *why,size_t size);
/* AIOS_BUSY while something of it is left. After the aios_devices it was attached to. */
int aios_vulkan_destroy(aios_vulkan *);
/* The table for aios_devices_attach. Its name is "vulkan". */
int aios_vulkan_backend(aios_vulkan *,aios_backend *);

/* A heap of Vulkan is a budget of the driver, not a piece of hardware. */
typedef struct {
    uint64_t bytes;
    uint32_t device_local;         /* VK_MEMORY_HEAP_DEVICE_LOCAL_BIT */
    int32_t domain;                /* the domain it is offered as, or -1: seen, not offered */
} aios_vulkan_heap;
typedef struct {
    uint32_t api_version,driver_version;         /* as Vulkan codes them */
    uint32_t software;             /* VK_PHYSICAL_DEVICE_TYPE_CPU */
    uint32_t timeline;             /* ends are told by timeline semaphores, else by fences */
    uint32_t budget;               /* VK_EXT_memory_budget: free memory is known */
    uint32_t import_alignment;     /* VK_EXT_external_memory_host; 0: aios_vulkan_import_host is refused */
    uint32_t lent,active;          /* the VkDevice is the application's; there is one */
    uint32_t broken;               /* 1: the VkDevice is lost */
    uint32_t queues,allocations,submissions;     /* of the adapter's, now */
    uint32_t heaps;
    aios_vulkan_heap heap[16];
    uint32_t engines;
    uint32_t family[AIOS_DEVICE_ENGINES];        /* queue family of each engine */
} aios_vulkan_device;
int aios_vulkan_describe(aios_vulkan *,uint32_t device,aios_vulkan_device *);
/* VkInstance, VkPhysicalDevice and VkDevice, for pipelines and command buffers of the
 * application's; makes the VkDevice if there is none yet. All of its queues, timeline
 * semaphores and importing of host memory are enabled as far as the device has them,
 * nothing else. The adapter's to keep. */
int aios_vulkan_handles(aios_vulkan *,uint32_t device,void **instance,void **physical,void **logical);

/* Has the adapter use a VkDevice of the application's, for features or extensions of its
 * choice. It has to be of the same physical device, stays the application's, and outlives
 * the adapter's use of it. Its queues are brought in with aios_vulkan_wrap_queue; none are
 * made. AIOS_BUSY: something made with the previous one is left. */
typedef struct {
    void *logical;                 /* VkDevice */
    const uint32_t *families;      /* queue families it was created with */
    uint32_t family_count;         /* 1..8 */
    uint32_t timeline;             /* 1: created with the feature timelineSemaphore */
    uint32_t import_host;          /* 1: created with VK_EXT_external_memory_host */
    uint32_t reserved;             /* 0 */
} aios_vulkan_lent;
int aios_vulkan_lend_device(aios_vulkan *,uint32_t device,const aios_vulkan_lent *);
/* A VkQueue of the application's, for aios_queue_adopt. Vulkan has nobody use a queue
 * while somebody else does: lock and unlock are called around every submission from here,
 * and the application holds the same lock around its own. NULL: it makes none. The VkQueue
 * is never destroyed; unwrap after aios_queue_destroy. */
typedef struct {
    void *queue;                   /* VkQueue */
    uint32_t family,reserved;      /* reserved: 0 */
    void (*lock)(void *user);
    void (*unlock)(void *user);
    void *user;
} aios_vulkan_queue;
int aios_vulkan_wrap_queue(aios_vulkan *,uint32_t device,const aios_vulkan_queue *,aios_native *);
int aios_vulkan_unwrap_queue(aios_vulkan *,uint32_t device,aios_native);

/* Submits work of the application's (VkSubmitInfo, n of them, may be 0) to a queue of the
 * runtime's, and gives the fence that is over when all of it is done, for
 * aios_operation_submitted with owned 1. queue: as aios_queue_describe gives it. */
int aios_vulkan_submit(aios_vulkan *,uint32_t device,aios_native queue,const void *submits,uint32_t n,aios_native *fence);
/* An end that the application's own submission signals, with owned 0: a VkFence, or a
 * timeline semaphore and the value it will have. It stays the application's. */
aios_native aios_vulkan_fence(uint64_t fence);
aios_native aios_vulkan_timeline(uint64_t semaphore,uint64_t value);

/* Memory: word[0] of an allocation is a VkBuffer, word[1] the VkDeviceMemory bound to it at
 * offset 0. The buffer is for storage, uniform, indirect and transfer use by all queue
 * families of the device. Memory of the application's is adopted in the same form.
 *
 * This makes such a buffer out of memory that the host already has, without copying it:
 * for aios_allocation_adopt, into the domain of the device that is the system's memory. The
 * address and the size are multiples of import_alignment. The memory stays the caller's,
 * and has to be there until release has been called, which frees only the buffer. */
int aios_vulkan_import_host(aios_vulkan *,uint32_t device,void *host,uint64_t bytes,aios_foreign_memory *);
#ifdef __cplusplus
}
#endif
#endif
