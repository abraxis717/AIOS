/* The rig with sessions. An application here is a block of memory with a state in it, which
   can be made smaller, shown, released and restored, or refuses at a chosen place. */
#ifndef AIOS_TEST_SESSION_RIG_H
#define AIOS_TEST_SESSION_RIG_H
#include "aios/breaker.h"
#include "aios/session.h"
#include "test_rig.h"
typedef struct {
    unsigned char *state;uint64_t bytes;       /* NULL: released */
    unsigned char *cache;uint64_t cache_bytes; /* what compacting drops */
    uint64_t check;                            /* of the state, as it was made */
    int quiet,refuse_quiesce;
    int fail_restore,fail_release,fail_view,fail_compact,fail_resume;    /* the next n */
    void (*during)(void *);void *with;         /* called while the lock is not held, in quiesce */
    atomic_int inside;                         /* two calls at once are a failure of the table */
} app;
typedef struct {
    rig g;
    aios_sessions *t;
    aios_session_contract contract;
    aios_breakers_config breakers;
    uint64_t available;                        /* for the samples */
} sessions_rig;
typedef struct {
    aios_sessions_config table;                /* size 0: the defaults with 64 sessions */
    int no_contract,no_table;
    const aios_codec *codec;
} sessions_rig_config;
void rig_sessions_open(sessions_rig *,const sessions_rig_config *);
void rig_sessions_shut(sessions_rig *);
void rig_look_at(sessions_rig *,uint64_t available);      /* one second later, one sample */
void rig_steady(sessions_rig *,uint64_t available);       /* until the breakers have settled */
/* A state of that size, compressible or not. */
void app_open(app *,uint64_t bytes,int compressible);
void app_close(app *);
int app_whole(const app *);
aios_session_spec rig_session_spec(app *);     /* an INSTANCE that can everything and is authorized */
aios_session rig_session(sessions_rig *,app *);
aios_session_view rig_view(sessions_rig *,aios_session);
aios_sessions_stats rig_sessions_stats(sessions_rig *);   /* checked against the sessions and the ledger */
#endif
