/* Anonymous private mappings for aios/memory.h on Linux and macOS. */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif
#include "aios/memory.h"
#include <sys/mman.h>
#include <unistd.h>

static void *acquire(void *context,size_t bytes) {
    (void)context;
    void *p=mmap(NULL,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    return p==MAP_FAILED?NULL:p;
}
static void release(void *context,void *base,size_t bytes){(void)context;(void)munmap(base,bytes);}
static int discard(void *context,void *start,size_t bytes) {
    (void)context;
#ifdef __linux__
    return madvise(start,bytes,MADV_DONTNEED);     /* reads as zero afterwards */
#else
    /* Elsewhere madvise does not promise zeroes: put a fresh mapping in place. */
    return mmap(start,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0)==start?0:-1;
#endif
}
static int protect(void *context,void *start,size_t bytes,int read_only) {
    (void)context;return mprotect(start,bytes,read_only?PROT_READ:PROT_READ|PROT_WRITE);
}
int aios_posix_memory(aios_memory_ops *out) {
    if(!out)return AIOS_INVALID;
    long page=sysconf(_SC_PAGESIZE);
    if(page<64 || (page&(page-1)))return AIOS_INTERNAL;
    *out=(aios_memory_ops){NULL,(size_t)page,acquire,release,discard,protect};
    return AIOS_OK;
}
