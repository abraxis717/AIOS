/* How much of this machine the session keeper may use, from what is really there. */
#ifndef AIOS_SESSIONS_POLICY_H
#define AIOS_SESSIONS_POLICY_H
#include "aios/instance.h"
typedef struct {
    uint64_t usable_bytes,graphics_bytes;      /* memory of the machine, and what graphics may take of it */
    uint32_t engines;                  /* browser engines at once */
    uint64_t engine_bytes;             /* most for each, kept free for it while it runs */
    uint64_t store_bytes;              /* of compressed state */
    uint64_t text_bytes;               /* of one page */
    uint64_t emergency_bytes;          /* never given to anybody: aios_breakers_defaults */
    uint64_t limit_bytes;              /* of all of the keeper's together */
    uint32_t sessions;
} keeper_policy;
/* AIOS_INVALID: below 1 GiB, which is too little for any of this. */
int keeper_policy_for(uint64_t usable_bytes,uint64_t graphics_bytes,keeper_policy *);
/* The machine as it is measured. graphics: what drivers report as in use, or, where a device
 * shares the memory and its driver reports nothing, a declared 1/16 of it, 512 MiB at most. */
int keeper_policy_here(const aios_platform *,keeper_policy *);
/* Into a setup with its defaults. A file may be read into it afterwards. */
void keeper_policy_apply(const keeper_policy *,aios_setup *);
#endif
