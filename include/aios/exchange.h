/* Communication inside one process: channels and publications.
 *
 * A channel is a bounded first-in, first-out queue. Every accepted message is
 * delivered to one receiver or discarded, once. Give a context a channel of its
 * own and it is a mailbox; owned by the application it is a queue that any
 * context may take from.
 *
 * A publication is a sequence of versions of one thing. Readers see the latest
 * complete version, or a retained older one, and keep it as long as they like.
 *
 * Both pass large data as references to sealed resources (aios/resource.h), never
 * as copies. Nothing blocks, nothing grows, nothing waits for all contexts, and
 * everything but creation works at zero entitlement. */
#ifndef AIOS_EXCHANGE_H
#define AIOS_EXCHANGE_H
#include "aios/resource.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct aios_exchange aios_exchange;
/* A channel or a publication. AIOS_STALE once destroyed, AIOS_FOREIGN if never
 * issued by this exchange or of the other kind. */
typedef struct {uint64_t exchange_id;uint32_t slot,generation;} aios_port;

typedef struct {
    uint32_t ports;                /* simultaneous channels and publications, 1..65536 */
    uint32_t reserved;             /* 0 */
} aios_exchange_config;
/* One exchange per authority, on its directory. */
int aios_exchange_create(aios_directory *,const aios_exchange_config *,aios_exchange **);

#define AIOS_PORT_READABLE 1u      /* the first message after none; a new version */
#define AIOS_PORT_WRITABLE 2u      /* room again after a full queue */
#define AIOS_PORT_CLOSED   4u
/* Optional. Runs on the thread that caused the event, with no AIOS lock held; it
 * may use any port and resume or submit work, but not destroy this port or retire
 * its owner. It has returned before the port can be destroyed. */
typedef void (*aios_port_notify)(void *user,aios_port,uint32_t events);

/* In every call below, a context given as NULL is the application, which may act
 * for anybody. The owner, a context or the application (generation 0), is the
 * only context that may close, destroy, receive or publish; from an
 * application-owned channel every context may receive. Any resident context may
 * send and read.
 *
 * AIOS_BUSY also while the owner is being retired. */

/* Ends sending or publishing. What is queued or retained stays available. */
int aios_port_close(aios_exchange *,const aios_drone *caller,aios_port);
/* Discards what is left. AIOS_BUSY while its notify runs. Retiring the owner with
 * aios_context_retire does the same to all its ports. */
int aios_port_destroy(aios_exchange *,const aios_drone *caller,aios_port);

/* --- channels ------------------------------------------------------------- */
#define AIOS_MESSAGE_INLINE_MAX 1024
typedef struct {
    aios_drone owner;
    uint32_t capacity;             /* messages, 1..65536 */
    uint32_t message_bytes;        /* most inline bytes, 0..AIOS_MESSAGE_INLINE_MAX */
    aios_port_notify notify;
    void *user;
} aios_channel_config;
/* The whole queue is allocated now; needs a current, non-draining publication
 * with room for it. */
int aios_channel_create(aios_exchange *,const aios_channel_config *,aios_port *);

typedef struct {
    const void *data;              /* copied; NULL if bytes is 0 */
    size_t bytes;
    /* Optional: held by the sender, with AIOS_RIGHT_SHARE. Acceptance moves it into
       the message, and the handle turns stale; a refusal leaves it as it was. */
    const aios_reference *reference;
    uint32_t rights;               /* of the receiver to it, at most the sender's */
    uint32_t reserved;             /* 0 */
    uint64_t tag;                  /* not interpreted */
    uint64_t expires_ns;           /* platform clock; not delivered after. 0: never */
} aios_message_spec;
/* AIOS_BUSY: full. AIOS_REFUSED: closed, or the reference may not be passed on. */
int aios_channel_send(aios_exchange *,aios_port,const aios_drone *sender,
                      const aios_message_spec *,uint64_t *sequence);

typedef struct {
    uint64_t sequence;             /* 1, 2, ... in the order of acceptance */
    uint64_t tag;
    aios_drone sender;             /* generation 0: the application */
    size_t bytes;
    aios_reference reference;      /* now the receiver's to release; serial 0: none */
} aios_message;
/* The oldest message, into a buffer of capacity bytes. AIOS_BUSY: empty.
 * AIOS_REFUSED: closed and empty. AIOS_OVERFLOW: the buffer is too small; bytes
 * says what is needed and the message stays. */
int aios_channel_receive(aios_exchange *,aios_port,const aios_drone *receiver,
                         void *buffer,size_t capacity,aios_message *);

/* --- publications --------------------------------------------------------- */
#define AIOS_PUBLICATION_RETAIN_MAX 8
typedef struct {
    aios_drone owner;
    uint32_t retain;               /* versions kept, 1..AIOS_PUBLICATION_RETAIN_MAX */
    uint32_t rights;               /* of readers: READ, or READ and SHARE */
    aios_port_notify notify;
    void *user;
} aios_publication_config;
int aios_publication_create(aios_exchange *,const aios_publication_config *,aios_port *);
/* Makes the resource behind the publisher's reference the next version, moving
 * the reference as a message would. The resource is sealed, so a version is
 * complete before anybody can see it. The oldest version beyond retain is let go;
 * its memory is freed when its last reader is done. */
int aios_publication_publish(aios_exchange *,aios_port,const aios_drone *publisher,
                             aios_reference,uint64_t *version);
/* A reference to the latest version, if it is newer than newer_than (0: any).
 * AIOS_BUSY: there is none. AIOS_REFUSED: closed, so there never will be. */
int aios_publication_acquire(aios_exchange *,aios_port,const aios_drone *reader,
                             uint64_t newer_than,aios_reference *,uint64_t *version);
/* A particular version. AIOS_STALE: no longer retained. AIOS_BUSY: not yet
 * published. AIOS_REFUSED: closed before it was. */
int aios_publication_acquire_version(aios_exchange *,aios_port,const aios_drone *reader,
                                     uint64_t version,aios_reference *);

typedef enum {AIOS_PORT_CHANNEL = 1, AIOS_PORT_PUBLICATION = 2} aios_port_kind;
typedef struct {
    /* Channel: accepted = delivered + discarded + expired + queued.
       Publication: accepted versions = discarded + queued (retained);
       delivered counts reads. */
    uint64_t accepted,delivered,discarded,expired;
    uint64_t refused;              /* full */
    uint64_t latest;               /* last sequence or version */
    uint64_t storage_bytes;
    aios_drone owner;
    uint32_t kind,closed;
    uint32_t queued,peak_queued,capacity,reserved;
} aios_port_info;
int aios_port_describe(aios_exchange *,aios_port,aios_port_info *);

typedef struct {
    /* Over all ports, including destroyed ones; same relations as above. */
    uint64_t messages_accepted,messages_delivered,messages_discarded,messages_expired,messages_refused;
    uint64_t versions_published,versions_discarded,versions_read;
    uint64_t notifications;
    uint64_t storage_bytes;        /* charged to AIOS_MEMORY_COMMUNICATION */
    uint64_t ports_created,ports_destroyed;
    uint32_t messages_queued,versions_retained,ports,peak_ports;
} aios_exchange_stats;
int aios_exchange_get_stats(aios_exchange *,aios_exchange_stats *);
/* Before the directory. AIOS_BUSY while a port exists. */
int aios_exchange_destroy(aios_exchange *);
#ifdef __cplusplus
}
#endif
#endif
