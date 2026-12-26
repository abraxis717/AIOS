/* What the adapter asks of Metal, as plain C. metal_bridge.m answers with Metal itself,
 * tests/mocks/mock_metal.c with an imitation. Each of these is one or two calls of Metal and
 * decides nothing. Objects are retained when they are handed out, and dropped once. */
#ifndef AIOS_METAL_CALLS_H
#define AIOS_METAL_CALLS_H
#include <stdint.h>

#define METAL_NAME 64
typedef struct {
    char name[METAL_NAME];
    uint64_t registry,working_set,largest_buffer;
    uint32_t unified,low_power,removable,headless;
} metal_facts;
typedef struct {void *from,*to;uint64_t from_offset,to_offset,bytes;} metal_blit;
typedef enum {METAL_OPEN,METAL_PENDING,METAL_DONE,METAL_FAILED} metal_stage;
/* MTLCommandBufferError */
enum {METAL_ACCESS_REVOKED=4,METAL_DEVICE_REMOVED=11};
typedef struct {
    uint32_t (*find)(void **device,uint32_t most);
    void (*facts)(void *device,metal_facts *);
    uint64_t (*allocated)(void *device);
    void (*drop)(void *object);
    void *(*queue)(void *device,uint32_t commands);
    /* reachable: by the host too, and *host is where. */
    void *(*buffer)(void *device,uint64_t bytes,int reachable,void **host);
    void *(*wrap)(void *device,void *host,uint64_t bytes);
    /* A command buffer with these copies, not committed. */
    void *(*blits)(void *queue,const metal_blit *,uint32_t n);
    int (*of_device)(void *commands,void *device);
    void (*keep)(void *object);
    void (*at_end)(void *commands,void (*ended)(void *user),void *user);
    void (*commit)(void *commands);
    metal_stage (*stage)(void *commands,int64_t *error);
} metal_calls;
extern const metal_calls aios_metal_native;
#endif
