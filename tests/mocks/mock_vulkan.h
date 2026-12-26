/* How a test directs the imitation of a Vulkan loader with its drivers in mock_vulkan.c.
 * The test loads the same file and looks up mock_vulkan_control. */
#ifndef MOCK_VULKAN_H
#define MOCK_VULKAN_H
#include <stdint.h>
/* 0: a graphics card: memory of its own, a window onto it, 3 kinds of queues, timelines.
   1: a processor's graphics: the system's memory, one queue, Vulkan 1.1 and nothing more.
   2: a device that is software. */
#define MOCK_VULKAN_DEVICES 3
typedef struct {
    int devices;                   /* 0..3 */
    uint32_t version;              /* of the loader; 0: it is 1.0 and does not say */
    int instance_error;            /* VkResult of vkCreateInstance */
    int hold;                      /* bit n: nothing is done on device n */
    uint64_t copy_ns;
    const char *fail;              /* a function that is to fail, */
    int after,times,result;        /* after so many calls, so often, with this VkResult */
} mock_vulkan_plan;
typedef struct {
    int instances,devices,buffers,memories,pools,semaphores,fences;
    uint64_t bytes,copies,submits;
    int violations;
    char violation[160];
} mock_vulkan_state;
typedef struct {
    void (*plan)(const mock_vulkan_plan *);
    void (*state)(mock_vulkan_state *);
    /* Every VkDevice there is of it is lost. later: what runs on it goes on until somebody
       waits for its queue. */
    void (*lose)(int device,int later);
} mock_vulkan_calls;
const mock_vulkan_calls *mock_vulkan_control(void);
#endif
