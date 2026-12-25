/* Optional local diagnostics of one runtime instance.
 *
 * Processes do not share runtime state. An application that wants its instance to
 * be visible to aiosctl or the desktop creates this object. It listens on a Unix
 * socket that only the same user (and root) can use and answers every connection
 * with one JSON snapshot. It reads nothing from the peer, changes nothing in the
 * runtime, and never uses the network. It costs one thread, asleep between
 * questions. */
#ifndef AIOS_DIAGNOSTICS_H
#define AIOS_DIAGNOSTICS_H
#include "aios/async.h"
#include "aios/control.h"
#include "aios/exchange.h"
#include "aios/fms.h"
#include "aios/ledger.h"
#include "aios/memory.h"
#include "aios/pool.h"
#include "aios/resource.h"
#ifdef __cplusplus
extern "C" {
#endif
#define AIOS_DIAGNOSTICS_FORMAT 1      /* "format" in the snapshot */
#define AIOS_DIAGNOSTICS_MAX 16384     /* a snapshot is never larger */

typedef struct {
    const char *name;                  /* 1..32 of a-z 0-9 - */
    /* Where to put <name>.<pid>.sock. NULL: $XDG_RUNTIME_DIR/aios. Created with
       access for the owner only. */
    const char *directory;
    aios_authority *authority;         /* required; everything below may be NULL */
    aios_registry *registry;
    aios_ledger *ledger;
    aios_fms *fms;
    aios_memory *memory;
    aios_directory *resources;
    aios_exchange *exchange;
    aios_pool *pool;
    aios_async *async;
    aios_control *control;
} aios_diagnostics_config;

typedef struct aios_diagnostics aios_diagnostics;
/* The named objects must outlive it: destroy it before them.
 * AIOS_REFUSED: no usable directory. */
int aios_diagnostics_create(const aios_platform *,const aios_diagnostics_config *,aios_diagnostics **);
/* The same snapshot, for the application itself. *length excludes the final 0.
 * AIOS_NOMEM: capacity too small. */
int aios_diagnostics_snapshot(aios_diagnostics *,char *buffer,size_t capacity,size_t *length);
/* Stops the thread and removes the socket. */
int aios_diagnostics_destroy(aios_diagnostics *);
#ifdef __cplusplus
}
#endif
#endif
