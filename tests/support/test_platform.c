#define _POSIX_C_SOURCE 200809L
#include "test_platform.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static int tp_create(void *context,void **out) {
    test_platform *tp=context;
    *out=NULL;
    if(tp->fail_create){tp->fail_create=0;return -1;}
    pthread_mutex_t *m=malloc(sizeof(*m));
    if(!m)return -1;
    pthread_mutexattr_t attr;
    if(pthread_mutexattr_init(&attr)!=0){free(m);return -1;}
    pthread_mutexattr_settype(&attr,PTHREAD_MUTEX_ERRORCHECK);
    int rc=pthread_mutex_init(m,&attr);
    pthread_mutexattr_destroy(&attr);
    if(rc!=0){free(m);return -1;}
    atomic_fetch_add(&tp->mutex_created,1);
    *out=m;return 0;
}
static int tp_lock(void *context,void *mutex) {
    test_platform *tp=context;
    if(tp->fail_lock)return -1;
    if(pthread_mutex_lock(mutex)!=0)return -1;
    atomic_fetch_add(&tp->locks,1);atomic_fetch_add(&tp->held,1);
    return 0;
}
static int tp_unlock(void *context,void *mutex) {
    test_platform *tp=context;
    if(tp->fail_unlock){
        if(tp->unlocks_before_failure>0)tp->unlocks_before_failure--;
        else {tp->fail_unlock=0;tp->stuck=mutex;return -1;}
    }
    if(pthread_mutex_unlock(mutex)!=0)return -1;
    atomic_fetch_sub(&tp->held,1);
    return 0;
}
static void tp_destroy(void *context,void *mutex) {
    test_platform *tp=context;
    pthread_mutex_destroy(mutex);free(mutex);
    atomic_fetch_add(&tp->mutex_destroyed,1);
}
static int tp_clock(void *context,uint64_t *out) {
    test_platform *tp=context;
    atomic_fetch_add(&tp->clock_reads,1);
    *out=atomic_load(&tp->now_ns);return 0;
}
aios_platform test_platform_init(test_platform *tp) {
    memset(tp,0,sizeof(*tp));
    aios_platform p={tp,tp_create,tp_lock,tp_unlock,tp_destroy,tp_clock};
    return p;
}
void test_platform_heal(test_platform *tp) {
    if(tp->stuck && pthread_mutex_unlock(tp->stuck)==0)atomic_fetch_sub(&tp->held,1);
    tp->stuck=NULL;
}
