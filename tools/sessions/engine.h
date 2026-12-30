/* Browser engines as managed workloads: each a program in a process of its own, admitted by
 * the FMS with all the memory it may ever use, bounded by a control group, and ended with it.
 *
 * Which browser it is only its program knows. That speaks frames (aios/link.h) on descriptors
 * 3 (in) and 4 (out), writes "READY" to its standard output when it can take the first, and
 * answers each frame with exactly one:
 *
 *   G address        load it              -> K or E
 *   X                look again           -> K or E
 *   R offset         text from there on   -> T and the bytes; no bytes: the end
 *
 *   K  status(4) text bytes(4) flags(4) length of address(2) address title     E  why
 *
 * Numbers have their least significant byte first. What comes from a page is data: it is
 * checked, cut to size and never acted on.
 *
 * All calls by one thread, the one that has created it: programs end with it. */
#ifndef AIOS_SESSIONS_ENGINE_H
#define AIOS_SESSIONS_ENGINE_H
#include "aios/instance.h"
#include "aios/workload.h"
#include "page.h"
#define ENGINES_MAX 8u
#define ENGINE_FRAME 4092u
typedef struct engines engines;
typedef struct {
    const aios_instance_parts *part;
    const char *program;               /* absolute path */
    const char *const *arguments;      /* from the name on */
    const char *const *environment;
    const char *group;                 /* delegated control group; NULL: no containment */
    uint32_t count;                    /* at once, 1..ENGINES_MAX */
    uint32_t tasks;
    uint64_t memory_bytes;             /* of each */
    uint64_t text_bytes;               /* most of one page */
    uint64_t admit_ns,start_ns,load_ns; /* longest time for each */
    /* Asked while waiting: 1 to give up, because memory is wanted for something else. */
    int (*hurry)(void *);void *user;
} engines_config;
/* AIOS_REFUSED: this group cannot contain them. */
int engines_create(const engines_config *,engines **);
void engines_destroy(engines *);
/* A free place, admitted, started and ready. AIOS_REFUSED: no memory now, or all are in use. why
 * (128 bytes) says more. */
int engine_start(engines *,uint32_t *at,char *why);
/* Whoever was refused memory may ask again after this, until it answers 0 and has said why.
 * *until is 0 at first. */
int engine_patient(engines *,uint64_t *until,char *why);
/* Loads address, or with NULL looks again at what is there. The facts and the text are the
 * page's afterwards; *text is allocated, and the caller's. */
int engine_load(engines *,uint32_t at,const char *address,page_facts *,char **text,uint32_t *bytes,char *why);
/* Asked to end, killed if it does not, cleared away. */
void engine_stop(engines *,uint32_t at);
/* 0: it is over, or was never there. bytes: what the system charges it with. */
int engine_alive(engines *,uint32_t at,uint64_t *bytes,int64_t *pid);
uint32_t engines_active(engines *),engines_count(engines *);
/* Notices ends. To be called now and then. */
void engines_step(engines *);
aios_workloads *engines_table(engines *);
#endif
