/* The session residency graph: which applications, windows, documents and web pages there
 * are, what they need of each other, and how much of each is in memory at the moment.
 *
 * A session has a logical number that stays, also when its process ends and another one
 * takes over. A process number is only a fact about it, valid together with the time the
 * process was started. Handles are place and generation: after a session has been retired
 * they are AIOS_STALE for ever.
 *
 * How many sessions are known is independent of how many are resident: one that is
 * RECONSTRUCTIBLE costs its place and a few hundred bytes, no process and no connection.
 *
 * Everything is made once, with fixed capacity. A full table refuses, and changes nothing.
 * The table has no thread, calls no operating system and decides nothing by itself: what
 * gives memory back is asked for by name, and allowed or refused by the breakers of the
 * FMS (aios/breaker.h). It ends no process. All of it, compressed state included, is in
 * memory only and is gone with the table. */
#ifndef AIOS_SESSION_H
#define AIOS_SESSION_H
#include "aios/api.h"
#include "aios/codec.h"
#include "aios/fms.h"
#ifdef __cplusplus
extern "C" {
#endif
#define AIOS_SESSIONS_MAX 65536u
#define AIOS_SESSION_LINKS_MAX 262144u
#define AIOS_SESSION_NAME 47u
#define AIOS_SESSION_DEPTH 16u         /* most owners above each other */

typedef enum {
    AIOS_SESSION_APPLICATION = 1,
    AIOS_SESSION_INSTANCE = 2,         /* of an application */
    AIOS_SESSION_PROCESS = 3,
    AIOS_SESSION_PROCESS_GROUP = 4,
    AIOS_SESSION_WINDOW = 5,
    AIOS_SESSION_DOCUMENT = 6,
    AIOS_SESSION_BROWSER = 7,          /* an engine that shows web pages */
    AIOS_SESSION_WEBSITE = 8,          /* one page, with or without an engine */
    AIOS_SESSION_RESOURCE = 9,         /* memory that several use */
    AIOS_SESSION_DESCRIPTOR = 10,      /* what something can be restored from */
    AIOS_SESSION_KINDS = 11
} aios_session_kind;
typedef enum {
    AIOS_BOND_OWNS = 1,            /* one owner at most, no circles */
    AIOS_BOND_DEPENDS = 2,         /* the first needs the second */
    AIOS_BOND_SHARES = 3,          /* the second is used by several; it counts once */
    AIOS_BOND_PRESENTS = 4,        /* a window what is in it */
    AIOS_BOND_EXECUTES = 5,        /* a process an instance or page */
    AIOS_BOND_RESTORES = 6,        /* the first is restored from the second */
    AIOS_BOND_PROTECTS = 7,        /* the second stays while the first is there */
    AIOS_BOND_KINDS = 8
} aios_session_bond;

/* ACTIVE - IDLE - QUIESCED - COMPACTED - COMPRESSED - RECONSTRUCTIBLE, and RETIRED when gone.
 *
 *   state            its memory                                 holds in the ledger
 *   ACTIVE, IDLE     resident                                   nothing of the table's
 *   QUIESCED         resident, all of it: standing still is     the same
 *                    not giving back
 *   COMPACTED        what the application kept, as measured     the same
 *   COMPRESSED       the original has been released             the compressed bytes
 *   RECONSTRUCTIBLE  none                                       nothing; its descriptor is
 *                                                               part of the table */
typedef enum {
    AIOS_RESIDENCY_NONE = 0,
    AIOS_RESIDENCY_ACTIVE = 1,
    AIOS_RESIDENCY_IDLE = 2,
    AIOS_RESIDENCY_QUIESCED = 3,
    AIOS_RESIDENCY_COMPACTED = 4,
    AIOS_RESIDENCY_COMPRESSED = 5,
    AIOS_RESIDENCY_RECONSTRUCTIBLE = 6,
    AIOS_RESIDENCY_RETIRED = 7
} aios_residency;

/* What its application can do; without the function in the contract the bit is refused. */
#define AIOS_SESSION_CAN_QUIESCE     1u
#define AIOS_SESSION_CAN_COMPACT     2u
#define AIOS_SESSION_CAN_COMPRESS    4u   /* its state can be shown as bytes, and made from them */
#define AIOS_SESSION_CAN_RECONSTRUCT 8u   /* it can be made anew from its descriptor */
#define AIOS_SESSION_CAPABILITIES   15u

/* What is true of it now; set by whoever knows. */
#define AIOS_SESSION_PINNED       1u   /* the user wants it to stay */
#define AIOS_SESSION_FOREGROUND   2u   /* it has the keyboard */
#define AIOS_SESSION_DIRTY        4u   /* unsaved work */
#define AIOS_SESSION_BUSY         8u   /* a command, download or playback is under way */
#define AIOS_SESSION_ESSENTIAL   16u   /* the desktop or the system needs it */
#define AIOS_SESSION_EXTERNAL    32u   /* holds something that cannot be made again: a
                                          connection, a device, a lock */
#define AIOS_SESSION_AUTHORIZED  64u   /* its owner allows that memory is taken back unasked */
#define AIOS_SESSION_FLAGS      127u

/* Why nothing is taken from it: the flags above but AUTHORIZED, and these. */
#define AIOS_PROTECTED_BY_DEPENDENT  128u  /* something active needs it */
#define AIOS_PROTECTED_BY_TIME       256u  /* resident for too short a time */
#define AIOS_PROTECTED_UNAUTHORIZED  512u  /* only if asked for by name */
#define AIOS_PROTECTED_NO_CONTRACT  1024u  /* its application has no way to */
#define AIOS_PROTECTED_RELEVANT     2048u  /* used too recently; advice, and only to reclaiming */

/* Explicit acts of the user. Nothing else makes a session relevant: no network traffic, no
 * timer, no processor time. */
typedef enum {
    AIOS_TOUCH_FOCUS = 1,
    AIOS_TOUCH_OPEN = 2,
    AIOS_TOUCH_INPUT = 3,
    AIOS_TOUCH_ACTIVATE = 4,
    AIOS_TOUCH_RESTORE = 5,
    AIOS_TOUCH_KINDS = 6
} aios_session_touch;

typedef struct {uint32_t slot,generation;uint64_t table_id;} aios_session;
typedef struct {uint32_t slot,generation;uint64_t table_id;} aios_session_link;

/* How an application takes part. Called with no lock held, one at a time for the same
 * session, and in the order of the states. user is what was given with the session. */
typedef struct {
    uint32_t size;                     /* sizeof(aios_session_contract) */
    uint32_t reserved;
    void *context;
    /* Its state does not change any more until resume. AIOS_BUSY: not now. */
    int (*quiesce)(void *context,aios_session,void *user);
    int (*resume)(void *context,aios_session,void *user);
    /* Drops what it can make again by itself. */
    int (*compact)(void *context,aios_session,void *user);
    /* Bytes it occupies, and how many of them the next step could give back. */
    int (*measure)(void *context,aios_session,void *user,uint64_t *resident,uint64_t *reclaimable);
    /* Its whole state in one piece, valid and unchanged until release or resume. */
    int (*view)(void *context,aios_session,void *user,const void **state,uint64_t *bytes);
    /* The original may go: a checked replacement is in the table. On failure all of it is
     * still there. */
    int (*release)(void *context,aios_session,void *user);
    /* From the bytes of view, or from its descriptor if it is reconstructed. On failure
     * nothing new is left, and it is called again when somebody asks again. */
    int (*restore)(void *context,aios_session,void *user,const void *state,uint64_t bytes);
} aios_session_contract;

typedef struct {
    uint32_t size;                     /* sizeof(aios_sessions_config) */
    uint32_t sessions,links;           /* capacities */
    uint32_t descriptors;              /* sessions that have one, at once */
    uint32_t descriptor_bytes;         /* of the largest, up to 65536 */
    uint32_t saving_permille;          /* compression that saves less is refused */
    uint64_t store_bytes;              /* of all compressed state together; 0: none is compressed */
    uint64_t object_bytes;             /* of one, before compression */
    uint64_t half_life_ns;             /* of relevance, where a session does not say */
    uint64_t min_residency_ns;         /* after each restoration nothing is taken unasked for this
                                          long, twice as long each time one follows another within
                                          eight times this, at most 64 times */
    uint64_t restore_interval_ns;      /* shortest time between two restorations of one */
    uint32_t reclaim_below;            /* only sessions less relevant than this are reclaimed,
                                        * unless the breakers say otherwise: aios_sessions_rank */
    uint32_t weight[AIOS_TOUCH_KINDS]; /* relevance after each kind of act; [0] unused */
    uint32_t reserved;
} aios_sessions_config;
#define AIOS_RELEVANCE_ONE 65536u      /* full relevance */
/* 1024 sessions, 4096 links, 512 descriptors of 2 KiB, 64 MiB of store, half life 10 min. */
int aios_sessions_defaults(aios_sessions_config *,uint32_t size);

/* The table belongs to an authority with a ledger, as that of workloads does. fms decides on
 * memory for compression and restoration, contract and codec (NULL: the built-in one) must
 * outlive the table. */
typedef struct aios_sessions aios_sessions;
int aios_sessions_create(const aios_platform *,const aios_sessions_config *,const aios_session_contract *,
                         const aios_codec *,aios_fms *,aios_sessions **);
/* Forgets everything, compressed state included. AIOS_BUSY while a call is under way. */
int aios_sessions_destroy(aios_sessions *);

typedef struct {
    uint32_t size;                     /* sizeof(aios_session_spec) */
    uint32_t kind;
    const char *name;                  /* up to AIOS_SESSION_NAME bytes; what is not printable is replaced */
    uint64_t logical;                  /* 0: the table chooses one */
    uint32_t capabilities,flags;
    uint64_t half_life_ns;             /* 0: that of the table */
    uint64_t restore_peak_bytes;       /* most that making it anew needs beyond its own bytes */
    uint64_t restore_cost_ns;          /* how long that takes, about; for the order of reclaiming */
    void *user;
} aios_session_spec;
/* AIOS_NOMEM: the table is full. AIOS_BUSY: this logical number is there already. It begins
 * ACTIVE, with the relevance of AIOS_TOUCH_OPEN. */
int aios_session_add(aios_sessions *,const aios_session_spec *,aios_session *);
/* Its links and its state go with it; what it owns stays, without an owner. AIOS_BUSY: a call is
 * under way with it, or something active depends on it. Ends no process. */
int aios_session_retire(aios_sessions *,aios_session);
int aios_session_find(aios_sessions *,uint64_t logical,aios_session *);
/* From *cursor (0: the first) on; *cursor is where to go on, 0 at the end. */
int aios_sessions_list(aios_sessions *,uint32_t *cursor,aios_session *,uint32_t capacity,uint32_t *count);

/* --- links ----------------------------------------------------------------------- */
/* AIOS_NOMEM: no place. AIOS_BUSY: there already, or it has an owner. AIOS_INVALID: would be a
 * circle of owners, or more than AIOS_SESSION_DEPTH of them. */
int aios_session_relate(aios_sessions *,aios_session from,aios_session_bond,aios_session to,aios_session_link *);
int aios_session_unrelate(aios_sessions *,aios_session_link);
/* Neighbours along links of one relation (0: any), against their direction if backwards. */
int aios_session_neighbours(aios_sessions *,aios_session,uint32_t relation,int backwards,aios_session *,uint32_t capacity,uint32_t *count);
/* Everything that can be reached from it that way, itself first, nearest first. *count is how
 * many were written; AIOS_BUSY if capacity did not suffice for all. */
int aios_session_reach(aios_sessions *,aios_session,uint32_t relation,int backwards,aios_session *,uint32_t capacity,uint32_t *count);

/* --- facts ------------------------------------------------------------------------- */
int aios_session_set_flags(aios_sessions *,aios_session,uint32_t set,uint32_t clear);
/* started: the system's time of its start, which no later process with this number has. */
int aios_session_set_process(aios_sessions *,aios_session,int64_t pid,uint64_t started);
/* AIOS_STALE: that is, or has become, another process. Ask before doing anything to one. */
int aios_session_is_process(aios_sessions *,aios_session,int64_t pid,uint64_t started);
int aios_session_by_process(aios_sessions *,int64_t pid,uint64_t started,aios_session *);
/* As measured by whoever can. shared: part of resident that counts at another session. */
int aios_session_set_memory(aios_sessions *,aios_session,uint64_t resident,uint64_t reclaimable,uint64_t shared);
int aios_session_set_user(aios_sessions *,aios_session,void *user);
int aios_session_rename(aios_sessions *,aios_session,const char *name);
/* What it can be made from: copied into the table. bytes 0: none. AIOS_NOMEM: no place. */
int aios_session_describe(aios_sessions *,aios_session,const void *descriptor,uint32_t bytes);
int aios_session_descriptor(aios_sessions *,aios_session,void *to,uint32_t capacity,uint32_t *bytes);

/* --- relevance ----------------------------------------------------------------------- */
/* R(t) = R0 * 2^(-(t-t0)/half life), in units of 1/AIOS_RELEVANCE_ONE. Never rises with time. */
uint32_t aios_relevance_after(uint32_t initial,uint64_t elapsed_ns,uint64_t half_life_ns);
/* An act of the user. Reaches the owners of the session and what a window presents as well,
 * and makes ACTIVE what was IDLE. What is not resident stays so: see wake. */
int aios_session_touched(aios_sessions *,aios_session,aios_session_touch);
/* Which one has the keyboard; the one before loses FOREGROUND. A handle of zeros: none. */
int aios_session_focus(aios_sessions *,aios_session);

/* --- residency ------------------------------------------------------------------------- */
/* One step or several towards less memory, up to target. Asked for by name: neither relevance
 * nor AUTHORIZED is needed, all other protection counts. *reached is the state it is in
 * afterwards. AIOS_REFUSED: protected, not possible, not permitted by the breakers, or not
 * compressible; aios_session_get tells which. The original state is there until a checked
 * replacement is. */
int aios_session_shrink(aios_sessions *,aios_session,aios_residency target,aios_residency *reached);
/* ACTIVE again. What it needs at most is reserved first. AIOS_REFUSED: no room, or not
 * permitted now; nothing is lost and it can be asked for again. AIOS_BUSY: too soon after the
 * last time. */
int aios_session_wake(aios_sessions *,aios_session);

typedef struct {
    aios_session session;
    uint64_t logical,reclaimable_bytes,priority;
    uint32_t relevance,deepest;        /* deepest: aios_residency it can go to */
} aios_session_candidate;
/* Those from which something could be taken now without asking, best first. Relevant ones are
 * among them only while the hard breaker is open, and then no further than COMPRESSED, or the
 * emergency breaker, and then as far as others. Whatever else protects a session still does. */
int aios_sessions_rank(aios_sessions *,aios_session_candidate *,uint32_t capacity,uint32_t *count);
typedef struct {
    uint32_t considered,shrunk,refused,reserved;
    uint64_t reclaimed_bytes;          /* measured before and after, as the contract tells */
} aios_reclaim_result;
/* Takes from the best candidates, until bytes have been given back or most of them have been
 * asked. deepest: how far to go. */
int aios_sessions_reclaim(aios_sessions *,uint64_t bytes,uint32_t most,aios_residency deepest,aios_reclaim_result *);
/* ACTIVE ones without the keyboard that nobody has touched for this long become IDLE. */
int aios_sessions_age(aios_sessions *,uint64_t idle_after_ns,uint32_t *changed);

/* --- looking ------------------------------------------------------------------------------ */
typedef struct {
    aios_session id;
    uint64_t logical;
    char name[AIOS_SESSION_NAME+1];
    uint32_t kind,state,capabilities,flags;
    uint32_t protection;               /* flags and AIOS_PROTECTED_ bits that hold now */
    uint32_t relevance;
    uint32_t last_touch;               /* aios_session_touch; 0: none since it was added */
    uint32_t links_out,links_in,active_dependents;
    uint32_t restorations,failures;
    int64_t pid;uint64_t started;      /* pid 0: none known */
    uint64_t resident_bytes,reclaimable_bytes,shared_bytes;
    uint64_t state_bytes,compressed_bytes;    /* of a COMPRESSED one */
    uint64_t restore_peak_bytes;
    uint32_t descriptor_bytes,incompressible;
    uint64_t now_ns,since_ns,touched_ns;
} aios_session_view;
int aios_session_get(aios_sessions *,aios_session,aios_session_view *,uint32_t size);
typedef struct {
    uint32_t capacity,registered,links_capacity,links;
    uint32_t resident,dormant;         /* up to COMPACTED, and from COMPRESSED on */
    uint32_t in_state[8];              /* by aios_residency */
    uint32_t descriptors,objects;
    uint64_t resident_bytes,reclaimable_bytes;
    uint64_t store_bytes,store_limit_bytes,state_bytes;    /* compressed, most, and expanded */
    uint64_t overhead_bytes,bytes_per_session,bytes_per_link,bytes_per_descriptor;
    uint64_t added,retired,transitions,invalid_transitions,capacity_refusals,stale;
    uint64_t compressions,incompressible,restorations,restore_failures,refused_protected,refused_memory;
    uint64_t reclaimed_bytes;
    uint64_t peak_scratch_bytes,peak_restore_bytes;
} aios_sessions_stats;
int aios_sessions_get_stats(aios_sessions *,aios_sessions_stats *,uint32_t size);
const char *aios_session_kind_name(uint32_t kind);
const char *aios_residency_name(uint32_t state);
const char *aios_bond_name(uint32_t relation);
#ifdef __cplusplus
}
#endif
#endif
