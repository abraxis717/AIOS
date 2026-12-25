/* Threads and condition variables for aios/pool.h on Linux and macOS. The only
 * difference is how each offers a relative wait on a monotonic clock. */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "aios/pool.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>

static int cond_create(void *context,void **out) {
    (void)context;*out=NULL;
    pthread_cond_t *c=malloc(sizeof(*c));if(!c)return -1;
    int rc;
#ifdef __APPLE__
    rc=pthread_cond_init(c,NULL);
#else
    pthread_condattr_t attr;
    if(pthread_condattr_init(&attr)!=0){free(c);return -1;}
    rc=pthread_condattr_setclock(&attr,CLOCK_MONOTONIC);
    if(rc==0)rc=pthread_cond_init(c,&attr);
    pthread_condattr_destroy(&attr);
#endif
    if(rc!=0){free(c);return -1;}
    *out=c;return 0;
}
static int cond_wait(void *context,void *cond,void *mutex) {
    (void)context;return pthread_cond_wait(cond,mutex);
}
static int cond_timedwait(void *context,void *cond,void *mutex,uint64_t ns) {
    (void)context;
    /* A very long wait is cut into days, each ending as a spurious wakeup, so
       that the deadline arithmetic cannot overflow. */
    const uint64_t day=UINT64_C(86400000000000);
    int cut=ns>day;
    if(cut)ns=day;
    struct timespec t;
    int rc;
#ifdef __APPLE__
    t.tv_sec=(time_t)(ns/1000000000u);t.tv_nsec=(long)(ns%1000000000u);
    rc=pthread_cond_timedwait_relative_np(cond,mutex,&t);
#else
    if(clock_gettime(CLOCK_MONOTONIC,&t)!=0)return -1;
    t.tv_sec+=(time_t)(ns/1000000000u);t.tv_nsec+=(long)(ns%1000000000u);
    if(t.tv_nsec>=1000000000L){t.tv_nsec-=1000000000L;t.tv_sec++;}
    rc=pthread_cond_timedwait(cond,mutex,&t);
#endif
    return rc==0?0:rc==ETIMEDOUT?!cut:-1;
}
static int cond_signal(void *context,void *cond){(void)context;return pthread_cond_signal(cond);}
static int cond_broadcast(void *context,void *cond){(void)context;return pthread_cond_broadcast(cond);}
static void cond_destroy(void *context,void *cond){(void)context;pthread_cond_destroy(cond);free(cond);}

typedef struct {pthread_t id;void (*entry)(void *);void *argument;} thread;
static void *trampoline(void *p){thread *t=p;t->entry(t->argument);return NULL;}
static int thread_create(void *context,void (*entry)(void *),void *argument,void **out) {
    (void)context;*out=NULL;
    thread *t=malloc(sizeof(*t));if(!t)return -1;
    t->entry=entry;t->argument=argument;
    if(pthread_create(&t->id,NULL,trampoline,t)!=0){free(t);return -1;}
    *out=t;return 0;
}
static int thread_join(void *context,void *p) {
    (void)context;thread *t=p;
    if(pthread_join(t->id,NULL)!=0)return -1;
    free(t);return 0;
}
/* The holder is on another processor and done within a fraction of the time that
   sleeping and waking would take. Should it have lost its processor, little is lost. */
static void pause_briefly(void) {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield");
#endif
}
static uint64_t now(void) {
    struct timespec t;
    return clock_gettime(CLOCK_MONOTONIC,&t)==0?(uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec:0;
}
int aios_posix_lock_briefly(void *context,void *mutex) {
    (void)context;
    if(pthread_mutex_trylock(mutex)==0)return 0;
    const uint64_t start=now(),most=500;
    unsigned pauses=1;
    /* A clock that fails or runs backwards ends it as well. */
    while(start && now()-start<most) {
        for(unsigned i=0;i<pauses;i++)pause_briefly();
        if(pauses<16)pauses*=2;
        if(pthread_mutex_trylock(mutex)==0)return 0;
    }
    return pthread_mutex_lock(mutex)==0?0:-1;
}
int aios_posix_threads(aios_thread_ops *out) {
    if(!out)return AIOS_INVALID;
    *out=(aios_thread_ops){NULL,cond_create,cond_wait,cond_timedwait,cond_signal,
                           cond_broadcast,cond_destroy,thread_create,thread_join};
    return AIOS_OK;
}
