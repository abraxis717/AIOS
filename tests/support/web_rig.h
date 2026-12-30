/* What the session keeper is made of, without its sockets: an instance, the graph, engines and
   pages. */
#ifndef AIOS_TEST_WEB_RIG_H
#define AIOS_TEST_WEB_RIG_H
#include "aios_test.h"
#include "../../tools/sessions/policy.h"
#include "../../tools/sessions/web.h"
typedef struct {
    const char *program,*worker;       /* worker: argument of the program, or NULL */
    const char *const *environment;    /* NULL: only a PATH */
    const char *group;                 /* delegated control group, or NULL */
    uint32_t count,pages;
    uint64_t engine_bytes,load_ns;
} web_rig_config;
typedef struct {
    aios_platform host;aios_instance *instance;aios_instance_parts part;
    aios_sessions *graph;engines *engines;web *web;
    int impatient;                     /* 1: gives up while it waits, as when memory is short */
} web_rig;
void web_rig_open(web_rig *,const web_rig_config *);
void web_rig_shut(web_rig *);
/* Everything reserved or in use in the ledger. */
uint64_t web_rig_charged(web_rig *);
aios_session_view web_rig_view(web_rig *,aios_session);
#endif
