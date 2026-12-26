/* An imitation of the calls in src/backends/metal/metal_calls.h, for tests/test_metal.c. It
 * copies with memcpy and is no evidence for Metal. */
#ifndef AIOS_MOCK_METAL_H
#define AIOS_MOCK_METAL_H
#include "metal_calls.h"

typedef struct {
    uint32_t devices;              /* 0..2: 0 like an Intel laptop, 1 like a card of its own */
    int hold;                      /* bit n: device n finishes nothing */
    int inside;                    /* 1: calls at the end come before commit has returned */
    int fail_buffer,fail_queue,fail_blits;       /* the next ones that give nothing */
    int64_t error;                 /* what the next command buffer to end ends with */
} mock_metal_plan;
void mock_metal_set(const mock_metal_plan *);
typedef struct {
    uint32_t objects;              /* retained by anybody */
    uint64_t bytes,copies,calls;
    uint64_t violations;char violation[128];
} mock_metal_state;
mock_metal_state mock_metal_look(void);
/* A command buffer of the application's: sets bytes of a buffer. */
void *mock_metal_commands(void *queue,void *buffer,uint64_t bytes,int value);
void *mock_metal_buffer(void *device,uint64_t bytes,void **host);
void *mock_metal_queue(void *device);
void mock_metal_commit(void *commands);
void mock_metal_drop(void *object);
/* The device is taken out: what runs ends with an error, now or (later) when it is let go on. */
void mock_metal_remove(uint32_t device,int later);
/* Ends the thread that finishes things, after all of them. */
void mock_metal_stop(void);
#endif
