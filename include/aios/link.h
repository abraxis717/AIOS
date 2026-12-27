/* A link: frames over a pair of one-way byte streams, for instance two pipes.
 *
 * A frame is its length as four bytes, least significant first, and then that many
 * bytes. A link has room for one frame in each direction and never more. Nothing here
 * waits, allocates after creation or calls the operating system: two functions of an
 * adapter do the reading and writing, and times are the caller's.
 *
 * Whatever makes the position in a stream uncertain ends the link for good. There is no
 * resynchronisation and no reconnection. */
#ifndef AIOS_LINK_H
#define AIOS_LINK_H
#include "aios/api.h"
#ifdef __cplusplus
extern "C" {
#endif
#define AIOS_LINK_PREFIX 4u
/* Length and payload together. A frame is written with one call, and this is what the
 * smallest pipe of the supported systems takes in one piece or not at all. */
#define AIOS_LINK_FRAME_MAX 4096u

/* Both return at once.
 * AIOS_OK: *done bytes were moved; 0 from read: the peer has closed.
 * AIOS_BUSY: nothing now, or interrupted before anything was moved; *done is not used.
 * AIOS_LOST: the peer is gone (write). Anything else: the stream has failed. */
typedef struct {
    void *context;
    int (*read)(void *context,void *to,uint32_t bytes,uint32_t *done);
    int (*write)(void *context,const void *from,uint32_t bytes,uint32_t *done);
} aios_link_io;
typedef struct {
    uint32_t payload_min,payload_max;  /* 1..AIOS_LINK_FRAME_MAX-AIOS_LINK_PREFIX */
    uint64_t frame_ns;                 /* a frame that has begun to arrive is complete after this; 0: no limit */
} aios_link_config;

typedef enum {
    AIOS_LINK_OPEN = 0,
    AIOS_LINK_CLOSED = 1,              /* by aios_link_close */
    AIOS_LINK_HUNG_UP = 2,             /* the peer closed, between two frames */
    AIOS_LINK_TRUNCATED = 3,           /* the peer closed within a frame */
    AIOS_LINK_BAD_LENGTH = 4,          /* shorter than payload_min or longer than payload_max */
    AIOS_LINK_SHORT_WRITE = 5,         /* the stream took part of a frame */
    AIOS_LINK_TOO_SLOW = 6,            /* a begun frame was not complete in time */
    AIOS_LINK_FAILED = 7               /* the stream reported an error */
} aios_link_condition;
typedef struct {
    uint32_t condition;                /* aios_link_condition */
    uint32_t arrived;                  /* a complete frame waits to be taken */
    uint32_t partial_bytes;            /* of a frame that is arriving */
    uint32_t stored;                   /* a frame waits to be written */
    uint64_t sent,received;            /* complete frames */
    uint64_t sent_bytes,received_bytes;/* with their lengths */
    uint64_t later;                    /* attempts to write that found no room */
    uint64_t refused;                  /* aios_link_send with a frame still stored */
    uint64_t expired;                  /* frames given up before a byte of them was written */
} aios_link_status;

typedef struct aios_link aios_link;
/* One thread at a time. The streams stay the adapter's, which closes them after the link. */
int aios_link_create(const aios_link_config *,const aios_link_io *,aios_link **);
void aios_link_destroy(aios_link *);
/* Takes a copy, and tries once to write it. AIOS_OK: it is written, or stored until the
 * stream has room; aios_link_status.stored tells which. deadline_ns 0: none. AIOS_BUSY: the
 * one before is still stored. AIOS_LOST: the link has ended. */
int aios_link_send(aios_link *,const void *payload,uint32_t bytes,uint64_t now_ns,uint64_t deadline_ns);
/* Tries once more to write what is stored, gives it up if its time is over, and reads what
 * there is of one frame. A bounded number of calls to the adapter. While a complete frame
 * waits to be taken nothing further is read. */
int aios_link_service(aios_link *,uint64_t now_ns);
/* Copies the frame that has arrived. AIOS_BUSY: none yet. AIOS_NOMEM: *bytes says how much it
 * needs; the frame stays. AIOS_LOST: none, and none will come. */
int aios_link_receive(aios_link *,void *payload,uint32_t capacity,uint32_t *bytes);
int aios_link_get_status(const aios_link *,aios_link_status *);
/* No more of either direction. A complete frame may still be taken. Repeating it is harmless. */
void aios_link_close(aios_link *);
#ifdef __cplusplus
}
#endif
#endif
