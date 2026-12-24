#define _POSIX_C_SOURCE 200809L
#include "aios/api.h"
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <limits.h>
static int create(void *context,void **out) {
    (void)context;
    if(!out)return -1;
    *out=NULL;pthread_mutex_t *m=malloc(sizeof(*m));if(!m)return -1;
    if(pthread_mutex_init(m,NULL)!=0){free(m);return -1;}
    *out=m;return 0;
}
static int lock(void *context,void *mutex){(void)context;return pthread_mutex_lock((pthread_mutex_t*)mutex);}
static int unlock(void *context,void *mutex){(void)context;return pthread_mutex_unlock((pthread_mutex_t*)mutex);}
static void destroy(void *context,void *mutex){(void)context;pthread_mutex_destroy((pthread_mutex_t*)mutex);free(mutex);}
static int clock_ns(void *context,uint64_t *out) {
    (void)context;
    if(!out)return -1;
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC,&ts)!=0 || ts.tv_sec<0 || ts.tv_nsec<0 ||
       ts.tv_nsec>=1000000000L)return -1;
    uint64_t s=(uint64_t)ts.tv_sec,n=(uint64_t)ts.tv_nsec;
    if(s>(UINT64_MAX-n)/1000000000ull)return -1;
    *out=s*1000000000ull+n;return 0;
}
int aios_posix_platform(aios_platform *out) {
    if(!out)return AIOS_INVALID;
    *out=(aios_platform){NULL,create,lock,unlock,destroy,clock_ns};
    return AIOS_OK;
}
