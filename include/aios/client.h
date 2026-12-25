/* Using a local service: another process of the same user, reached over a Unix socket.
 *
 *   connect -> call ... next, next, ... -> close
 *
 * A call is one message to the service and any number of pieces back, followed by one
 * end. Several calls may be under way on a connection; what comes back is delivered in
 * the order in which it arrives.
 *
 * Needs no runtime in this process: no authority, no entitlement, no thread. Nothing is
 * shared but messages: handles of a runtime mean nothing outside the process that
 * issued them and never travel. docs/local-services.md has the protocol. Linux only. */
#ifndef AIOS_CLIENT_H
#define AIOS_CLIENT_H
#include "aios/api.h"
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

#define AIOS_SERVICE_PROTOCOL 1u           /* the version these declarations speak */
#define AIOS_SERVICE_NAME_MAX 32           /* of a-z 0-9 - */
#define AIOS_SERVICE_TITLE_MAX 64
#define AIOS_SERVICE_MESSAGE_MAX (UINT32_C(16)<<20)

typedef enum {
    AIOS_SERVICE_READY = 1,
    AIOS_SERVICE_WAITING = 2,              /* no lane is granted: calls are accepted and wait */
    AIOS_SERVICE_CLOSING = 3               /* takes no more calls */
} aios_service_condition;
typedef struct {
    uint32_t condition;                    /* aios_service_condition */
    uint32_t lanes;                        /* granted to the runtime behind the service */
    uint32_t connections,connection_limit;
    uint32_t calls;                        /* unfinished, of all connections */
    uint32_t reserved;
} aios_service_state;
typedef struct {
    char name[AIOS_SERVICE_NAME_MAX+1],title[AIOS_SERVICE_TITLE_MAX+1];
    char software[30];                     /* aios_version of the service */
    uint32_t protocol;                     /* the version agreed on */
    uint32_t message_bytes;                /* longest message of a call */
    uint32_t piece_bytes;                  /* longest piece of an answer */
    uint32_t calls;                        /* unfinished at once on this connection */
    uint64_t capabilities;                 /* flags the service defines */
    aios_service_state state;              /* when the connection was made */
} aios_service_info;

typedef struct {
    const char *service;                   /* its name, or the absolute path of a socket */
    const char *directory;                 /* of the sockets; NULL: $XDG_RUNTIME_DIR/aios/services */
    uint64_t timeout_ns;                   /* for connecting and greeting; 0: 5 s */
    uint32_t piece_bytes;                  /* longest piece wanted; 0: as the service has it */
    uint32_t reserved;                     /* 0 */
} aios_client_config;
typedef struct aios_client aios_client;
/* AIOS_REFUSED: nobody listens there, or the service takes nobody now, for lack of
 * capacity or because it is closing. AIOS_BUSY: no answer in time, or all its connections are
 * taken. AIOS_FOREIGN: it belongs to another user, or speaks no version of the protocol
 * that this library does. error (may be NULL) says so in words. Nothing is retried:
 * whoever wants to wait for a service calls again. */
int aios_client_connect(const aios_client_config *,aios_client **,char *error,size_t error_size);
int aios_client_describe(const aios_client *,aios_service_info *);

/* These three may be called by any thread, also while another one is in next.
 *
 * Sends a call and does not wait for its answer. operation belongs to the service.
 * data is copied. AIOS_OK: it is on its way, and its end will be delivered exactly once.
 * On anything else nothing was sent. AIOS_BUSY: as many calls as the service allows are
 * unfinished, or it did not take the message within timeout_ns. AIOS_INVALID: longer
 * than message_bytes. AIOS_REFUSED: the connection is lost. */
int aios_client_call(aios_client *,uint32_t operation,const void *data,size_t bytes,
                     uint64_t timeout_ns,uint64_t *id);
/* Asks for a call to be stopped. Its end comes in any case, and says what became of it. */
int aios_client_cancel(aios_client *,uint64_t id);
/* Asks how the service is; the answer is an event. Answered even while all its lanes
 * are at work, so no answer means that the process itself is stuck. One at a time. */
int aios_client_ask(aios_client *);

typedef enum {
    AIOS_CLIENT_PIECE = 1,                 /* id, kind, data */
    AIOS_CLIENT_END = 2,                   /* id, outcome, code: the last of this call */
    AIOS_CLIENT_STATE = 3                  /* data is an aios_service_state */
} aios_client_event_type;
typedef enum {
    AIOS_CALL_DONE = 0,
    AIOS_CALL_FAILED = 1,                  /* by the service; code is its own */
    AIOS_CALL_CANCELLED = 2,
    AIOS_CALL_EXPIRED = 3,                 /* longer than the service allows */
    AIOS_CALL_REFUSED = 4,                 /* not begun; code is an aios_status */
    AIOS_CALL_LOST = 5                     /* the connection ended first; nobody knows how far it got */
} aios_call_outcome;
typedef struct {
    uint64_t id;
    uint32_t type,kind;                    /* kind: chosen by the service, 0 for the answer proper */
    uint32_t outcome;int32_t code;
    const void *data;size_t bytes;         /* valid until the next call of aios_client_next */
} aios_client_event;
/* The next event, waiting up to timeout_ns. By one thread at a time. AIOS_BUSY: none came.
 * AIOS_REFUSED: the connection is lost and every call has had its end. Whoever does not
 * call it slows down its own connection and no other. */
int aios_client_next(aios_client *,uint64_t timeout_ns,aios_client_event *);
/* For poll and the like: readable when next may have something. After it was, call next
 * with timeout 0 until it is AIOS_BUSY. Neither read nor close it. */
int aios_client_descriptor(const aios_client *,int *descriptor);
/* The service is told by the end of the connection and stops what is unfinished. Not
 * while another thread uses the client. */
int aios_client_close(aios_client *);
#ifdef __cplusplus
}
#endif
#endif
