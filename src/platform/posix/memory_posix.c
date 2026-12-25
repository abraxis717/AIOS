/* Anonymous private mappings for aios/memory.h on Linux and macOS. */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _DEFAULT_SOURCE
#endif
#include "aios/memory.h"
#include <sys/mman.h>
#include <unistd.h>

#define SMALL_ARENA ((size_t)64<<20)
static void *acquire(void *context,size_t bytes) {
    (void)context;
    void *p=mmap(NULL,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if(p==MAP_FAILED)return NULL;
#ifdef MADV_NOHUGEPAGE
    /* A host that uses huge pages everywhere would make 2 MiB resident for every
       small block in a new place. A large arena is left to the host's policy. */
    if(bytes<SMALL_ARENA)(void)madvise(p,bytes,MADV_NOHUGEPAGE);
#endif
    return p;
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
