/* Pressure stall triggers: the kernel watches, one thread sleeps in poll. */
#define _GNU_SOURCE
#include "linux_host.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/vfs.h>
#include <unistd.h>

#define STACK_BYTES 65536
struct aios_host_notifier {
    aios_host_notifier_config config;
    int trigger,stop;
    pthread_t thread;
    _Atomic uint64_t notices;
    atomic_int withdrawn;
};
static void *listen_for_stalls(void *argument) {
    aios_host_notifier *n=argument;
    struct pollfd f[2]={{n->trigger,POLLPRI,0},{n->stop,POLLIN,0}};
    for(;;) {
        if(poll(f,2,-1)<0) {
            if(errno==EINTR)continue;
            break;
        }
        if(f[1].revents)return NULL;
        if(f[0].revents&(POLLERR|POLLNVAL|POLLHUP))break;
        if(!(f[0].revents&POLLPRI))continue;
        /* At most once per window: the kernel sees to that. */
        atomic_fetch_add(&n->notices,1);
        aios_linux_alarm(n->config.sampler,n->config.window_ns);
        n->config.notify(n->config.user);
    }
    atomic_store(&n->withdrawn,1);
    return NULL;
}
int aios_host_notifier_create(const aios_host_notifier_config *c,aios_host_notifier **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!c || !c->sampler || !c->notify || c->window_ns<UINT64_C(500000000) || c->window_ns>UINT64_C(10000000000) ||
       c->stall_ns<1000 || c->stall_ns>c->window_ns)return AIOS_INVALID;
    char path[1024],text[64];
    const char *root=c->signal_root?c->signal_root:"/proc";
    int length=snprintf(path,sizeof(path),"%s/pressure/memory",root);
    if(length<0 || (size_t)length>=sizeof(path))return AIOS_INVALID;
    aios_host_notifier *n=calloc(1,sizeof(*n));if(!n)return AIOS_NOMEM;
    n->config=*c;n->config.signal_root=NULL;n->stop=-1;
    int rc=AIOS_REFUSED;
    n->trigger=open(path,O_RDWR|O_NONBLOCK|O_CLOEXEC);
    if(n->trigger<0)goto fail;
    length=snprintf(text,sizeof(text),"some %llu %llu",(unsigned long long)(c->stall_ns/1000),
        (unsigned long long)(c->window_ns/1000));
    /* A plain file would take the text, too, but never report anything. */
    struct statfs where;
    if(fstatfs(n->trigger,&where)!=0 || where.f_type!=PROC_SUPER_MAGIC ||
       write(n->trigger,text,(size_t)length+1)!=length+1)goto fail;
    rc=AIOS_INTERNAL;
    n->stop=eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK);
    if(n->stop<0)goto fail;
    pthread_attr_t a;
    if(pthread_attr_init(&a)!=0)goto fail;
    (void)pthread_attr_setstacksize(&a,STACK_BYTES);        /* or the default */
    int failed=pthread_create(&n->thread,&a,listen_for_stalls,n);
    pthread_attr_destroy(&a);
    if(failed)goto fail;
    *out=n;return AIOS_OK;
fail:
    if(n->trigger>=0)close(n->trigger);
    if(n->stop>=0)close(n->stop);
    free(n);return rc;
}
int aios_host_notifier_status(aios_host_notifier *n,uint64_t *notices) {
    if(notices)*notices=0;
    if(!n || !notices)return AIOS_INVALID;
    *notices=atomic_load(&n->notices);
    return atomic_load(&n->withdrawn)?AIOS_REFUSED:AIOS_OK;
}
int aios_host_notifier_destroy(aios_host_notifier *n) {
    if(!n)return AIOS_INVALID;
    uint64_t one=1;
    if(write(n->stop,&one,sizeof(one))!=(ssize_t)sizeof(one) || pthread_join(n->thread,NULL)!=0)return AIOS_INTERNAL;
    close(n->trigger);close(n->stop);free(n);return AIOS_OK;
}
