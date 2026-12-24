/* Core-private declarations. Not part of the public ABI. */
#ifndef AIOS_CORE_INTERNAL_H
#define AIOS_CORE_INTERNAL_H
#include "aios/api.h"
#include <stddef.h>
#include <stdlib.h>

/* Allocation boundary. The qualification build redirects these to a
   fault-injecting allocator to exercise every failure path. */
#ifdef AIOS_CALLOC
void *AIOS_CALLOC(size_t count,size_t size);
void AIOS_FREE(void *pointer);
#else
#define AIOS_CALLOC calloc
#define AIOS_FREE free
#endif

static inline int aios_valid_platform(const aios_platform *p) {
    return p && p->mutex_create && p->mutex_lock && p->mutex_unlock && p->mutex_destroy;
}
#endif
