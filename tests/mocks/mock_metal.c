#define _POSIX_C_SOURCE 200809L
#include "mock_metal.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum kind {DEVICE=0x4d01,QUEUE,BUFFER,COMMANDS};
typedef struct object {
    enum kind kind;int count;
    struct object *of;             /* the device; of a command buffer the queue */
    uint32_t index;                /* of a device */
    uint8_t *at;uint64_t bytes;int own,reachable;                /* buffer */
    uint32_t most,running;         /* queue */
    struct object *next;           /* command buffers of all queues, as committed */
    metal_stage stage;int64_t error;int removed;
    metal_blit *blit;uint32_t blits;struct object *fill;uint64_t fill_bytes;int fill_value;uint32_t rounds;
    void (*ended[4])(void *);void *user[4];int handlers;
} object;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t change=PTHREAD_COND_INITIALIZER;
static mock_metal_plan plan={.devices=1};
static mock_metal_state state;
static object devices[2]={{.kind=DEVICE,.count=1},{.kind=DEVICE,.count=1,.index=1}};
static int removed[2];
static object *first;
static pthread_t thread;static int started,stopping;

static void wrong(const char *what){if(!state.violations++)(void)snprintf(state.violation,sizeof(state.violation),"%s",what);}
static object *is(void *p,enum kind k){object *o=p;if(!o || o->kind!=k || o->count<1){wrong("not an object of that kind, or one that is gone");abort();}return o;}
static object *make(enum kind k,object *of) {
    object *o=calloc(1,sizeof(*o));if(!o)abort();
    o->kind=k;o->count=1;o->of=of;of->count++;state.objects++;return o;
}
/* The lock is held. */
static void drop(object *o) {
    if(o->count<1){wrong("dropped once too often");return;}
    if(--o->count || o->kind==DEVICE)return;
    object *of=o->of;
    if(o->kind==BUFFER){state.bytes-=o->bytes;if(o->own)free(o->at);}
    if(o->kind==QUEUE && o->running)wrong("a queue went before its work");
    if(o->kind==COMMANDS) {
        for(uint32_t i=0;i<o->blits;i++){drop(o->blit[i].from);drop(o->blit[i].to);}
        if(o->fill)drop(o->fill);
        free(o->blit);
    }
    o->kind=0;free(o);state.objects--;drop(of);
}
static object *device_of(const object *o){while(o->kind!=DEVICE)o=o->of;return &devices[o->index];}

/* The lock is held on entry and exit. Ends one that may, in the order of each queue. */
static int finish(void) {
    object **at=&first,*o;
    for(;*at;at=&(*at)->next) {
        o=*at;
        if(plan.hold&(1<<device_of(o)->index) && !o->removed)continue;
        int behind=0;
        for(object *b=first;b!=o;b=b->next)if(b->of==o->of)behind=1;
        if(!behind)break;
    }
    if(!(o=*at))return 0;
    *at=o->next;
    int64_t error=removed[device_of(o)->index]?METAL_DEVICE_REMOVED:plan.error;
    if(!removed[device_of(o)->index])plan.error=0;
    if(!error) {
        for(uint32_t i=0;i<o->blits;i++) {
            const metal_blit *b=&o->blit[i];object *f=is(b->from,BUFFER),*t=is(b->to,BUFFER);
            memcpy(t->at+b->to_offset,f->at+b->from_offset,b->bytes);state.copies++;
        }
        if(o->fill && !o->rounds)memset(is(o->fill,BUFFER)->at,o->fill_value,o->fill_bytes);
        for(uint64_t i=0;o->rounds && i<o->fill_bytes/4;i++) {
            uint32_t *x=(uint32_t*)(void*)is(o->fill,BUFFER)->at+i;
            for(uint32_t r=0;r<o->rounds;r++)*x=*x*1664525u+1013904223u;
        }
    }
    o->stage=error?METAL_FAILED:METAL_DONE;o->error=error;o->of->running--;
    const int n=o->handlers;
    (void)pthread_cond_broadcast(&change);
    for(int i=0;i<n;i++) {
        state.calls++;
        (void)pthread_mutex_unlock(&lock);
        o->ended[i](o->user[i]);
        (void)pthread_mutex_lock(&lock);
    }
    drop(o);
    return 1;
}
static void *finisher(void *none) {
    (void)none;(void)pthread_mutex_lock(&lock);
    while(!stopping)if(plan.inside || !finish())(void)pthread_cond_wait(&change,&lock);
    (void)pthread_mutex_unlock(&lock);
    return NULL;
}

#define LOCKED(...) do{(void)pthread_mutex_lock(&lock);__VA_ARGS__;(void)pthread_mutex_unlock(&lock);}while(0)
static uint32_t find(void **out,uint32_t most) {
    uint32_t n=0;
    LOCKED(for(;n<plan.devices && n<most;n++){devices[n].count++;out[n]=&devices[n];});
    return n;
}
static void facts(void *d,metal_facts *out) {
    uint32_t i;LOCKED(i=is(d,DEVICE)->index);
    *out=(metal_facts){.registry=0x100000400+i,.working_set=(i?UINT64_C(4)<<30:UINT64_C(1536)<<20),.largest_buffer=UINT64_C(1)<<30,
        .unified=!i,.low_power=!i,.removable=i,.headless=i};
    (void)snprintf(out->name,sizeof(out->name),"Mock Metal %s",i?"card":"integrated");
}
static uint64_t allocated(void *d){uint64_t n;LOCKED((void)is(d,DEVICE);n=state.bytes);return n;}
static void drop_any(void *o){LOCKED(drop(o));}
static void keep(void *o){LOCKED(((object*)o)->count++);}
static void *queue(void *d,uint32_t commands) {
    object *q=NULL;
    LOCKED(if(plan.fail_queue)plan.fail_queue--;else {q=make(QUEUE,is(d,DEVICE));q->most=commands;});
    return q;
}
static void *buffer(void *d,uint64_t bytes,int reachable,void **host) {
    object *b=NULL;void *p=NULL;
    *host=NULL;
    LOCKED(if(plan.fail_buffer)plan.fail_buffer--;
        else if(posix_memalign(&p,16384,(size_t)bytes)==0) {
            b=make(BUFFER,is(d,DEVICE));b->at=p;b->bytes=bytes;b->own=1;b->reachable=reachable;state.bytes+=bytes;if(reachable)*host=p;
        });
    return b;
}
static void *wrap(void *d,void *host,uint64_t bytes) {
    object *b=NULL;const uint64_t page=(uint64_t)sysconf(_SC_PAGESIZE);
    LOCKED(if((uintptr_t)host%page || bytes%page)wrong("memory that is not of whole pages");
        if(plan.fail_buffer)plan.fail_buffer--;else {b=make(BUFFER,is(d,DEVICE));b->at=host;b->bytes=bytes;b->reachable=1;state.bytes+=bytes;});
    return b;
}
static object *commands_on(object *q) {
    if(q->running>=q->most)wrong("a command buffer was asked for that Metal would make wait");
    q->running++;
    object *c=make(COMMANDS,q);c->stage=METAL_OPEN;return c;
}
static void *blits(void *on,const metal_blit *b,uint32_t n) {
    object *c=NULL;
    (void)pthread_mutex_lock(&lock);
    if(plan.fail_blits)plan.fail_blits--;
    else {
        object *q=is(on,QUEUE);c=commands_on(q);
        c->blit=calloc(n,sizeof(*b));if(!c->blit)abort();
        for(uint32_t i=0;i<n;i++) {
            object *f=is(b[i].from,BUFFER),*t=is(b[i].to,BUFFER);
            if(device_of(f)!=device_of(q) || device_of(t)!=device_of(q))wrong("a buffer of another device");
            if((b[i].from_offset|b[i].to_offset|b[i].bytes)&3)wrong("not whole words");
            if(!b[i].bytes || b[i].from_offset+b[i].bytes>f->bytes || b[i].to_offset+b[i].bytes>t->bytes)wrong("outside of a buffer");
            f->count++;t->count++;c->blit[i]=b[i];c->blits++;
        }
    }
    (void)pthread_mutex_unlock(&lock);
    return c;
}
static int of_device(void *c,void *d){int same;LOCKED(same=device_of(is(c,COMMANDS))==is(d,DEVICE));return same;}
static void at_end(void *commands,void (*ended)(void *),void *user) {
    LOCKED(object *c=is(commands,COMMANDS);
        if(c->stage!=METAL_OPEN || c->handlers==4)wrong("a wish to be called after the commit");
        else {c->ended[c->handlers]=ended;c->user[c->handlers++]=user;});
}
static void commit(void *commands) {
    (void)pthread_mutex_lock(&lock);
    object *c=is(commands,COMMANDS),**at=&first;
    if(c->stage!=METAL_OPEN)wrong("committed twice");
    c->stage=METAL_PENDING;c->count++;
    while(*at)at=&(*at)->next;
    *at=c;
    if(!started && !plan.inside){
        static int asked;if(!asked++ && atexit(mock_metal_stop)!=0)abort();
        started=1;if(pthread_create(&thread,NULL,finisher,NULL)!=0)abort();
    }
    if(plan.inside)while(finish()){}
    (void)pthread_cond_broadcast(&change);
    (void)pthread_mutex_unlock(&lock);
}
static metal_stage stage(void *commands,int64_t *error) {
    metal_stage s;
    LOCKED(object *c=is(commands,COMMANDS);s=c->stage;*error=c->error);
    return s;
}
const metal_calls aios_metal_native={find,facts,allocated,drop_any,queue,buffer,wrap,blits,of_device,keep,at_end,commit,stage};

void mock_metal_set(const mock_metal_plan *p) {
    LOCKED(if(p->devices!=plan.devices)removed[0]=removed[1]=0;
        plan=*p;(void)pthread_cond_broadcast(&change));
}
mock_metal_state mock_metal_look(void){mock_metal_state s;LOCKED(s=state);return s;}
void *mock_metal_buffer(void *d,uint64_t bytes,void **host){return buffer(d,bytes,1,host);}
void *mock_metal_queue(void *d){return queue(d,64);}
void *mock_metal_commands(void *q,void *b,uint64_t bytes,int value) {
    object *c;
    LOCKED(c=commands_on(is(q,QUEUE));c->fill=is(b,BUFFER);c->fill->count++;c->fill_bytes=bytes;c->fill_value=value);
    return c;
}
void mock_metal_commit(void *c){commit(c);}
void mock_metal_drop(void *o){drop_any(o);}
void mock_metal_remove(uint32_t i,int later) {
    LOCKED(removed[i]=1;
        if(!later)for(object *c=first;c;c=c->next)if(device_of(c)==&devices[i])c->removed=1;
        (void)pthread_cond_broadcast(&change));
}
void mock_metal_stop(void) {
    int was;
    LOCKED(was=started;stopping=1;(void)pthread_cond_broadcast(&change));
    if(was)(void)pthread_join(thread,NULL);
    LOCKED(started=stopping=0);
}

/* --- the computation of qualification/devices, by the processor ------------------------- */
#include "aios/backends/metal.h"
#include "../../qualification/devices/kernels.h"
typedef struct {aios_metal *adapter;uint32_t device;} imitation;
static int kernel_open(const aios_backend_loaded *loaded,void *adapter,uint32_t device,uint32_t engine,void **out,char *why,size_t size) {
    imitation *k=malloc(sizeof(*k));if(!k)return AIOS_NOMEM;
    (void)loaded;(void)engine;(void)why;(void)size;*k=(imitation){adapter,device};*out=k;return AIOS_OK;
}
static int kernel_submit(void *kernel,aios_native q,aios_native memory,uint32_t n,uint32_t rounds,aios_native *fence) {
    imitation *k=kernel;object *c;
    LOCKED(c=commands_on(is((void*)(uintptr_t)q.word[0],QUEUE));c->fill=is((void*)(uintptr_t)memory.word[0],BUFFER);c->fill->count++;
        c->fill_bytes=n*4ull;c->rounds=rounds);
    const int rc=aios_metal_watch(k->adapter,k->device,c,fence);
    if(rc==AIOS_OK)commit(c);
    drop_any(c);return rc;
}
static uint64_t kernel_ns(void *kernel){(void)kernel;return 0;}
const device_kernel kernel_metal={"metal",kernel_open,kernel_submit,kernel_ns,free};
