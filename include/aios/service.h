/* Offering a local service: calls of other processes of the same user become requests of
 * this one, on its lanes and within its entitlement.
 *
 * Every connection is a context. It is admitted like one, with a budget for all it will
 * ever need: its buffers here, and what the application grants it on top. If it cannot
 * be admitted, the peer is told; once it is, neither contraction nor zero entitlement
 * affects more than when its calls run. When the peer goes, its calls are cancelled and
 * the context is retired.
 *
 * It costs one thread, asleep until something arrives, however many peers there are. The
 * socket is a file only this user can reach; there is no network listener.
 * An application that needs no peers needs none of this. Linux only. */
#ifndef AIOS_SERVICE_H
#define AIOS_SERVICE_H
#include "aios/client.h"
#include "aios/instance.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct aios_service aios_service;
typedef struct aios_call aios_call;

/* Who is calling, as the kernel says. connection is this library's own name for it: it
 * is never reused, and the peer does not learn it. */
typedef struct {uint32_t uid,gid;int32_t pid;uint32_t reserved;uint64_t connection;} aios_peer;
typedef struct {
    uint64_t id;                           /* chosen by the peer, unique in its connection */
    uint32_t operation,bytes;
    const void *data;                      /* the message; until the call has ended */
    aios_peer peer;
    aios_drone context;                    /* of the connection */
    aios_request request;                  /* for aios_service_resume */
    void *state;                           /* as last set with aios_call_set_state */
} aios_call_info;

#define AIOS_SERVICE_ORDERED 1u            /* calls of one connection run one after another */
typedef struct {
    const char *name;                      /* 1..32 of a-z 0-9 -; one service at a time has it */
    const char *title;                     /* for people; NULL: the name */
    const char *directory;                 /* NULL: $XDG_RUNTIME_DIR/aios/services; made if absent */
    uint64_t capabilities;                 /* yours to define; told to every peer */
    /* All bounded, all allocated when a connection is admitted. 0: the value in brackets. */
    uint32_t connections;                  /* at once, 1..256 (8) */
    uint32_t calls;                        /* unfinished per connection, 1..64 (4) */
    uint32_t message_bytes;                /* longest message and piece, up to 16 MiB (64 KiB) */
    uint32_t answer_bytes;                 /* not yet taken by the peer, at least twice that (4 times) */
    uint64_t private_bytes;                /* of the context, for the application */
    uint64_t call_ns;                      /* longest time a call may take, waiting included; 0: any */
    uint32_t flags,reserved;
    /* The work, on a lane; the contract of aios_task_run. DONE and a negative code end
       the call as done or failed. AIOS_TASK_DEFER: called again after aios_service_resume,
       or when there is room for an answer that was refused; possibly sooner, so it looks
       at its state each time. Cancellation, time limit and a lost peer all show in
       aios_lane_cancel_requested. */
    int (*serve)(void *user,aios_call *,aios_lane_view *);
    /* All optional, called one at a time by the thread of the service, so they should be
       quick. connected: anything but AIOS_OK turns the peer away with that status.
       ended: once for every call that was accepted, whether serve ever saw it or not, after
       its last run; frees what the state refers to. disconnected: the last thing before the
       context is retired, only after a connected that said AIOS_OK. */
    int (*connected)(void *user,const aios_peer *,aios_drone context);
    void (*ended)(void *user,const aios_call_info *,uint32_t outcome);
    void (*disconnected)(void *user,const aios_peer *,aios_drone context);
    void *user;
} aios_service_config;
/* On the authority, memory, pool, threads and platform of parts, and on its control if
 * there is one; the rest is not used.
 * Calls take deferrable places of the pool. AIOS_REFUSED: no usable directory. AIOS_BUSY:
 * the name is taken. AIOS_NOMEM: the arena could never hold one connection. */
int aios_service_create(const aios_instance_parts *,const aios_service_config *,aios_service **);

/* --- inside serve ---------------------------------------------------------- */
int aios_call_describe(aios_call *,aios_call_info *);
/* A pointer that lasts from one run of the call to the next. */
int aios_call_set_state(aios_call *,void *state);
/* Sends a piece of the answer. Never waits: AIOS_BUSY, when the peer does not keep up,
 * means that nothing was sent; return AIOS_TASK_DEFER and send it in the next run. AIOS_STALE: nobody
 * wants it any more; return soon. AIOS_INVALID: longer than piece_bytes, which is what
 * both sides agreed on and at most message_bytes. */
int aios_call_answer(aios_call *,uint32_t kind,const void *data,size_t bytes);
int aios_call_piece_bytes(aios_call *,uint32_t *bytes);

/* From any thread: runs a deferred call again, as aios_async_resume. */
int aios_service_resume(aios_service *,aios_request);

typedef struct {
    /* connections = refused (before they were admitted) + closed + those open. */
    uint64_t connections,refused,closed;
    /* calls = done + failed + cancelled + expired + those unfinished. */
    uint64_t calls,done,failed,cancelled,expired;
    uint64_t calls_refused;                /* told so, and never begun */
    uint64_t pieces,bytes_in,bytes_out;    /* of messages and pieces, without headers */
    uint64_t held_back;                    /* pieces refused with AIOS_BUSY */
    uint64_t violations;                   /* connections ended for breaking the protocol */
} aios_service_stats;
int aios_service_get_state(aios_service *,aios_service_state *);
int aios_service_get_stats(aios_service *,aios_service_stats *);
/* Takes no more connections and calls, lets the accepted ones finish, or with cancel
 * stops them, and ends the service, all within timeout_ns. AIOS_BUSY: not yet; call
 * again. Before the pool and the instance. */
int aios_service_close(aios_service *,int cancel,uint64_t timeout_ns);
#ifdef __cplusplus
}
#endif
#endif
