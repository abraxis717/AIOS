/* Web pages as sessions: which are open, which have a browser engine, and how they become
 * smaller and come back. Knows no particular browser.
 *
 *   ACTIVE           an engine and its text, or after reading alone only the text
 *   COMPACTED        the text; no engine, no process, no connection
 *   COMPRESSED       the text, compressed in the store
 *   RECONSTRUCTIBLE  its descriptor: address, title, how far it was read
 *
 * To be made anew a page is asked for with GET at its address, and nothing else is ever
 * repeated. Forms, scripts' state and sockets are gone with the engine.
 *
 * All calls by one thread, but web_make and web_describe. */
#ifndef AIOS_SESSIONS_WEB_H
#define AIOS_SESSIONS_WEB_H
#include "engine.h"
#define THING_PAGE 1
#define THING_PROGRAM 2
typedef struct web web;
typedef struct {
    aios_ledger *ledger;const aios_platform *platform;
    engines *engines;                  /* NULL: none can be started; pages can still be kept */
    uint32_t pages;                    /* capacity */
    uint64_t text_bytes;
} web_config;
web *web_make(const web_config *);
/* Which table its pages are in; before the first page. */
void web_use(web *,aios_sessions *);
void web_destroy(web *);
/* The contract of the graph for things of kind THING_PAGE. */
int web_quiesce(web *,aios_session,void *),web_resume(web *,aios_session,void *),web_compact(web *,aios_session,void *),
    web_measure(web *,aios_session,void *,uint64_t *resident,uint64_t *reclaimable),
    web_view(web *,aios_session,void *,const void **,uint64_t *),web_release(web *,aios_session,void *),
    web_restore(web *,aios_session,void *,const void *,uint64_t);
/* What the user asks for. why is 128 bytes. */
int web_open(web *,const char *url,aios_session *,char *why);
int web_go(web *,aios_session,const char *url,char *why);          /* another address in the same session */
/* Its text from offset on, up to 32 KiB, into the reader's hands; valid until the next call. An
 * engine is only started if there is no text left anywhere. */
int web_text(web *,aios_session,uint32_t offset,const char **text,uint32_t *bytes,uint32_t *total,char *why);
int web_wake(web *,aios_session,char *why);                        /* with an engine */
int web_close(web *,aios_session);
/* Ends of engines that nobody asked for; memory in use. */
void web_step(web *);
uint32_t web_lost(web *);
int web_facts(aios_sessions *,aios_session,page_facts *);
#endif
