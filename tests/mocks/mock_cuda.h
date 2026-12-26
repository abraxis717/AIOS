/* How a test directs the imitation of NVIDIA's libraries in mock_cuda.c. The test loads
 * the same file and looks up mock_cuda_control; the adapter does not know. */
#ifndef MOCK_CUDA_H
#define MOCK_CUDA_H
#include <stdint.h>
#define MOCK_DEVICES 3
typedef struct {
    /* Before the adapter is made. */
    int devices;                   /* 0..MOCK_DEVICES */
    int init_error;                /* what cuInit answers */
    int management_error;          /* what nvmlInit_v2 answers */
    int unknown_to_management;     /* bit n: nvml does not know device n */
    /* Any time. */
    int hold;                      /* bit n: nothing is done on device n */
    uint64_t copy_ns;              /* how long each copy takes */
    int fail_copies_after;         /* so many copies succeed, then one fails. -1: none */
    int fail_records;              /* the next n records of an event fail */
    int peers;                     /* 1: device 0 and 1 reach each other */
    int gone;                      /* bit n: nvml says GPU_IS_LOST */
} mock_cuda_plan;
typedef struct {
    int contexts,retained;         /* made by the application; references to primary ones */
    int streams,events,allocations,initialisations;
    uint64_t allocated_bytes,copies,calls;
    /* Uses that the documentation forbids: a stream or an event in the wrong context, a
       thing used after its destruction, memory freed while a copy uses it, ... */
    int violations;
    char violation[160];           /* the first one */
} mock_cuda_state;
typedef struct {
    void (*plan)(const mock_cuda_plan *);
    void (*state)(mock_cuda_state *);
    /* The context of a device, or this one, answers only this error from now on. */
    void (*breaks)(int device,int error);
    int (*depth)(void);            /* contexts on the stack of the calling thread */
    void *(*current)(void);
    void *(*context_create)(int device);
    void (*context_destroy)(void *);
    void *(*stream_create)(void *context);
    void (*stream_destroy)(void *);
    void (*work)(void *stream,uint64_t ns);      /* like a kernel that runs so long */
    void *(*event_create)(void *context);
    void (*event_record)(void *event,void *stream);
    void (*event_destroy)(void *);
    uint64_t (*memory_create)(void *context,uint64_t bytes);
    void (*memory_destroy)(void *context,uint64_t);
} mock_cuda_calls;
const mock_cuda_calls *mock_cuda_control(void);
#endif
