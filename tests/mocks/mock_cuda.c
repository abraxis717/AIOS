/* An imitation of libcuda.so.1 and libnvidia-ml.so.1 for tests of the CUDA adapter. No
 * NVIDIA code, no NVIDIA hardware: "device" memory is memory of the host, a copy is a
 * memcpy that happens when its time has come. Passing with this says that the adapter
 * follows the documented rules, and nothing about any real device.
 *
 * It is stricter than the driver has to be: what the documentation forbids or leaves open
 * is counted as a violation. */
#define _POSIX_C_SOURCE 200809L
#include "mock_cuda.h"
#include "cuda_api.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MANY 4096
#define EXPORT __attribute__((visibility("default")))
enum {CONTEXT=0x0c0c,STREAM=0x57ea,EVENT=0xe7e7,DEAD=0xdead};
struct CUctx_st {int magic,device,error,users;struct CUevent_st *events;};
typedef struct work {struct work *next;uint64_t end;void *to;const void *from;size_t bytes;uint64_t number;} work;
struct CUstream_st {int magic;struct CUctx_st *context;work *first,*last;uint64_t given,done;};
struct CUevent_st {int magic;struct CUevent_st *next;struct CUctx_st *context;struct CUstream_st *stream;uint64_t number;};
typedef struct {uint64_t at,bytes;struct CUctx_st *context;int host;} piece;
static const struct {const char *name;uint64_t bytes;int major,minor,integrated;unsigned pci;} KIND[MOCK_DEVICES]={
    {"Mock accelerator A",UINT64_C(24)<<30,12,0,0,0x2c3110de},
    {"Mock accelerator B",UINT64_C(8)<<30,7,5,0,0x1e8110de},
    {"Mock accelerator C (integrated)",UINT64_C(4)<<30,8,7,1,0x229e10de}};
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static mock_cuda_plan plan={.devices=2,.fail_copies_after=-1};
static mock_cuda_state state;
static struct CUctx_st primary[MOCK_DEVICES];
static piece pieces[MANY];
static uint64_t used[MOCK_DEVICES];
static int started,managed;
static _Thread_local struct CUctx_st *stack[16];
static _Thread_local int depth;

static void wrong(const char *function,const char *what) {
    if(!state.violations++)(void)snprintf(state.violation,sizeof(state.violation),"%s: %s",function,what);
}
#define WRONG(what) wrong(__func__,what)
#define ENTER do{(void)pthread_mutex_lock(&lock);state.calls++;}while(0)
#define LEAVE(answer) do{CUresult a_=(CUresult)(answer);(void)pthread_mutex_unlock(&lock);return a_;}while(0)
#define STARTED if(!started){WRONG("before cuInit");LEAVE(3);}
/* The current context of the thread, usable, or the function ends here. */
#define CURRENT(x) STARTED struct CUctx_st *x=depth?stack[depth-1]:NULL; \
    if(!x){WRONG("no context is current");LEAVE(CUDA_ERROR_INVALID_CONTEXT);} \
    if(x->magic!=CONTEXT)LEAVE(CUDA_ERROR_CONTEXT_IS_DESTROYED); \
    if(x->error)LEAVE(x->error)
static uint64_t now(void) {
    struct timespec t;(void)clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec;
}
/* Does what is due. A broken context does nothing any more. */
static void advance(struct CUstream_st *s) {
    if(s->context->magic!=CONTEXT || s->context->error || plan.hold>>s->context->device&1)return;
    for(uint64_t t=now();s->first && s->first->end<=t;) {
        work *w=s->first;
        if(w->bytes)memmove(w->to,w->from,w->bytes);
        s->done=w->number;s->first=w->next;if(!s->first)s->last=NULL;
        free(w);
    }
}
static CUresult submit(struct CUstream_st *s,void *to,const void *from,size_t bytes,uint64_t ns) {
    work *w=calloc(1,sizeof(*w));if(!w)return CUDA_ERROR_OUT_OF_MEMORY;
    uint64_t begin=now();
    if(s->last && s->last->end>begin)begin=s->last->end;
    *w=(work){NULL,begin+ns,to,from,bytes,++s->given};
    if(s->last)s->last->next=w;else s->first=w;
    s->last=w;
    return CUDA_SUCCESS;
}
static piece *find(uint64_t at,uint64_t bytes) {
    for(int i=0;i<MANY;i++)if(pieces[i].bytes && at>=pieces[i].at && at-pieces[i].at+bytes<=pieces[i].bytes)return &pieces[i];
    return NULL;
}
static struct CUstream_st *streams[MANY];
static int busy(const piece *p) {
    for(int i=0;i<MANY;i++)if(streams[i] && streams[i]->context->magic==CONTEXT && !streams[i]->context->error)
        for(const work *w=streams[i]->first;w;w=w->next)
            if(w->bytes && (((uintptr_t)w->to>=p->at && (uintptr_t)w->to<p->at+p->bytes) ||
                            ((uintptr_t)w->from>=p->at && (uintptr_t)w->from<p->at+p->bytes)))return 1;
    return 0;
}

/* --- cuda.h --------------------------------------------------------------------- */
EXPORT CUresult cuInit(unsigned flags) {
    ENTER;
    if(flags)WRONG("flags must be 0");
    if(plan.init_error)LEAVE(plan.init_error);
    if(!plan.devices)LEAVE(CUDA_ERROR_NO_DEVICE);
    started=1;state.initialisations++;LEAVE(CUDA_SUCCESS);
}
EXPORT CUresult cuDriverGetVersion(int *v){*v=13050;return CUDA_SUCCESS;}
EXPORT CUresult cuDeviceGetCount(int *n){ENTER;STARTED *n=plan.devices;LEAVE(CUDA_SUCCESS);}
EXPORT CUresult cuDeviceGet(CUdevice *d,int i){ENTER;STARTED if(i<0 || i>=plan.devices)LEAVE(101);*d=i;LEAVE(CUDA_SUCCESS);}
EXPORT CUresult cuDeviceGetName(char *out,int n,CUdevice d){(void)snprintf(out,(size_t)n,"%s",KIND[d].name);return CUDA_SUCCESS;}
static void identify(char *b,int d){for(int i=0;i<16;i++)b[i]=(char)(0x30+d*0x40+i);}
EXPORT CUresult cuDeviceGetUuid(CUuuid *u,CUdevice d){identify(u->bytes,d);return CUDA_SUCCESS;}
EXPORT CUresult cuDeviceGetUuid_v2(CUuuid *u,CUdevice d){identify(u->bytes,d);return CUDA_SUCCESS;}
EXPORT CUresult cuDeviceTotalMem_v2(size_t *n,CUdevice d){*n=(size_t)KIND[d].bytes;return CUDA_SUCCESS;}
EXPORT CUresult cuDeviceGetAttribute(int *out,CUdevice_attribute a,CUdevice d) {
    switch((unsigned)a) {
    case CU_DEVICE_ATTRIBUTE_INTEGRATED:*out=KIND[d].integrated;break;
    case CU_DEVICE_ATTRIBUTE_UNIFIED_ADDRESSING:*out=1;break;
    case CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR:*out=KIND[d].major;break;
    case CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR:*out=KIND[d].minor;break;
    default:return (CUresult)1;
    }
    return CUDA_SUCCESS;
}
EXPORT CUresult cuDeviceCanAccessPeer(int *can,CUdevice a,CUdevice b) {
    ENTER;STARTED if(a==b)LEAVE(101);
    *can=plan.peers && a<2 && b<2;LEAVE(CUDA_SUCCESS);
}
EXPORT CUresult cuDevicePrimaryCtxRetain(CUcontext *out,CUdevice d) {
    ENTER;STARTED
    struct CUctx_st *x=&primary[d];
    if(x->magic!=CONTEXT)*x=(struct CUctx_st){CONTEXT,d,0,0,NULL};
    if(x->error)LEAVE(x->error);
    x->users++;state.retained++;*out=x;LEAVE(CUDA_SUCCESS);
}
static CUevent event_new(struct CUctx_st *x) {
    CUevent e=calloc(1,sizeof(*e));if(!e)return NULL;
    e->magic=EVENT;e->context=x;e->next=x->events;x->events=e;state.events++;return e;
}
static void event_end(CUevent e) {
    CUevent *at=&e->context->events;
    while(*at!=e)at=&(*at)->next;
    *at=e->next;e->magic=DEAD;state.events--;free(e);
}
/* A context goes, and with it whatever is left in it. Only a broken one may leave something. */
static void stream_end(struct CUstream_st *);
static CUresult give(const char *,struct CUctx_st *,uint64_t,int);
static void context_end(const char *function,struct CUctx_st *x,int allowed) {
    int left=0;
    while(x->events){event_end(x->events);left++;}
    for(int i=0;i<MANY;i++)if(streams[i] && streams[i]->context==x){stream_end(streams[i]);left++;}
    for(int i=0;i<MANY;i++)if(pieces[i].bytes && pieces[i].context==x){(void)give(function,x,pieces[i].at,pieces[i].host);left++;}
    if(left && !allowed && !x->error)wrong(function,"something is left in the context");
    x->magic=DEAD;
}
EXPORT CUresult cuDevicePrimaryCtxRelease_v2(CUdevice d) {
    ENTER;STARTED
    if(primary[d].users<=0){WRONG("released more often than retained");LEAVE(CUDA_ERROR_INVALID_CONTEXT);}
    state.retained--;
    if(!--primary[d].users)context_end(__func__,&primary[d],0);
    LEAVE(CUDA_SUCCESS);
}
EXPORT CUresult cuCtxPushCurrent_v2(CUcontext x) {
    ENTER;STARTED
    if(!x || x->magic!=CONTEXT)LEAVE(CUDA_ERROR_INVALID_CONTEXT);
    if(depth==16){WRONG("too deep");LEAVE(999);}
    stack[depth++]=x;LEAVE(CUDA_SUCCESS);
}
EXPORT CUresult cuCtxPopCurrent_v2(CUcontext *x) {
    ENTER;STARTED
    if(!depth){WRONG("nothing was pushed");LEAVE(CUDA_ERROR_INVALID_CONTEXT);}
    *x=stack[--depth];LEAVE(CUDA_SUCCESS);
}
EXPORT CUresult cuCtxGetDevice(CUdevice *d){ENTER;CURRENT(x);*d=x->device;LEAVE(CUDA_SUCCESS);}
EXPORT CUresult cuMemGetInfo_v2(size_t *left,size_t *total) {
    ENTER;CURRENT(x);
    *total=(size_t)KIND[x->device].bytes;*left=(size_t)(KIND[x->device].bytes-used[x->device]);LEAVE(CUDA_SUCCESS);
}
static CUresult take(struct CUctx_st *x,uint64_t *at,size_t n,int host) {
    if(!n)return (CUresult)1;
    if(!host && n>KIND[x->device].bytes-used[x->device])return CUDA_ERROR_OUT_OF_MEMORY;
    for(int i=0;i<MANY;i++)if(!pieces[i].bytes) {
        /* Untouched pages cost nothing, so large ones are possible. */
        void *p=NULL;if(posix_memalign(&p,512,n)!=0)return CUDA_ERROR_OUT_OF_MEMORY;
        pieces[i]=(piece){(uintptr_t)p,n,x,host};*at=(uintptr_t)p;
        if(!host)used[x->device]+=n;
        state.allocations++;state.allocated_bytes+=n;return CUDA_SUCCESS;
    }
    return CUDA_ERROR_OUT_OF_MEMORY;
}
static CUresult give(const char *function,struct CUctx_st *x,uint64_t at,int host) {
    for(int i=0;i<MANY;i++)if(pieces[i].bytes && pieces[i].at==at) {
        if(pieces[i].host!=host || pieces[i].context!=x)wrong(function,"not of this kind, or of another context");
        for(int s=0;s<MANY;s++)if(streams[s])advance(streams[s]);
        if(busy(&pieces[i]))wrong(function,"a copy still uses it");
        if(!host)used[pieces[i].context->device]-=pieces[i].bytes;
        state.allocations--;state.allocated_bytes-=pieces[i].bytes;
        free((void*)(uintptr_t)at);pieces[i].bytes=0;return CUDA_SUCCESS;
    }
    wrong(function,"unknown address");return (CUresult)1;
}
EXPORT CUresult cuMemAlloc_v2(CUdeviceptr *out,size_t n) {
    ENTER;CURRENT(x);uint64_t at=0;CUresult r=take(x,&at,n,0);if(r==CUDA_SUCCESS)*out=at;LEAVE(r);
}
EXPORT CUresult cuMemFree_v2(CUdeviceptr at){ENTER;CURRENT(x);LEAVE(give(__func__,x,at,0));}
EXPORT CUresult cuMemAllocHost_v2(void **out,size_t n) {
    ENTER;CURRENT(x);uint64_t at=0;CUresult r=take(x,&at,n,1);if(r==CUDA_SUCCESS)*out=(void*)(uintptr_t)at;LEAVE(r);
}
EXPORT CUresult cuMemFreeHost(void *p){ENTER;CURRENT(x);LEAVE(give(__func__,x,(uintptr_t)p,1));}
/* What every copy has in common. from and to: memory of a device (1) or of the host (0)? */
static CUresult transfer(const char *function,struct CUctx_st *x,uint64_t to,int to_kind,uint64_t from,int from_kind,size_t n,CUstream s) {
    if(!s || s->magic!=STREAM){wrong(function,"not a stream");return (CUresult)400;}
    if(s->context!=x){wrong(function,"the stream is of another context");return (CUresult)400;}
    const piece *a=find(to,n),*b=find(from,n);
    if((to_kind==1 && (!a || a->host)) || (from_kind==1 && (!b || b->host))) {
        wrong(function,"not memory of a device");return (CUresult)1;
    }
    if((to_kind==0 && a && !a->host) || (from_kind==0 && b && !b->host))wrong(function,"memory of a device");
    if(plan.fail_copies_after>=0 && !plan.fail_copies_after--)return CUDA_ERROR_NOT_SUPPORTED;
    state.copies++;
    CUresult r=submit(s,(void*)(uintptr_t)to,(const void*)(uintptr_t)from,n,plan.copy_ns);
    advance(s);return r;
}
EXPORT CUresult cuMemcpyHtoDAsync_v2(CUdeviceptr to,const void *from,size_t n,CUstream s) {
    ENTER;CURRENT(x);LEAVE(transfer(__func__,x,to,1,(uintptr_t)from,0,n,s));
}
EXPORT CUresult cuMemcpyDtoHAsync_v2(void *to,CUdeviceptr from,size_t n,CUstream s) {
    ENTER;CURRENT(x);LEAVE(transfer(__func__,x,(uintptr_t)to,0,from,1,n,s));
}
EXPORT CUresult cuMemcpyDtoDAsync_v2(CUdeviceptr to,CUdeviceptr from,size_t n,CUstream s) {
    ENTER;CURRENT(x);LEAVE(transfer(__func__,x,to,1,from,1,n,s));
}
EXPORT CUresult cuMemcpyPeerAsync(CUdeviceptr to,CUcontext a,CUdeviceptr from,CUcontext b,size_t n,CUstream s) {
    ENTER;CURRENT(x);
    const piece *p=find(to,n),*q=find(from,n);
    if(!p || !q || p->context!=a || q->context!=b)WRONG("a context that the memory is not of");
    LEAVE(transfer(__func__,x,to,1,from,1,n,s));
}
static struct CUstream_st *stream_new(struct CUctx_st *x) {
    for(int i=0;i<MANY;i++)if(!streams[i]) {
        struct CUstream_st *s=calloc(1,sizeof(*s));if(!s)return NULL;
        s->magic=STREAM;s->context=x;streams[i]=s;state.streams++;return s;
    }
    return NULL;
}
static void stream_end(struct CUstream_st *s) {
    for(int i=0;i<MANY;i++)if(streams[i]==s)streams[i]=NULL;
    while(s->first){work *w=s->first;s->first=w->next;free(w);}
    s->magic=DEAD;state.streams--;free(s);
}
EXPORT CUresult cuStreamCreate(CUstream *out,unsigned flags) {
    ENTER;CURRENT(x);if(flags>1)WRONG("unknown flags");
    CUstream s=stream_new(x);if(s)*out=s;LEAVE(s?CUDA_SUCCESS:CUDA_ERROR_OUT_OF_MEMORY);
}
EXPORT CUresult cuStreamDestroy_v2(CUstream s) {
    ENTER;CURRENT(x);
    if(s->magic!=STREAM || s->context!=x){WRONG("not a stream of this context");LEAVE(400);}
    advance(s);if(s->first)WRONG("work is left on it");       /* allowed, but then nobody can ask any more */
    stream_end(s);LEAVE(CUDA_SUCCESS);
}
EXPORT CUresult cuStreamQuery(CUstream s) {
    ENTER;CURRENT(x);
    if(s->magic!=STREAM){WRONG("not a stream");LEAVE(400);}
    if(s->context->error)LEAVE(s->context->error);
    advance(s);LEAVE(s->first?CUDA_ERROR_NOT_READY:CUDA_SUCCESS);
}
EXPORT CUresult cuStreamGetCtx(CUstream s,CUcontext *out) {
    ENTER;CURRENT(x);if(s->magic!=STREAM){WRONG("not a stream");LEAVE(400);}
    *out=s->context;LEAVE(CUDA_SUCCESS);
}
EXPORT CUresult cuEventCreate(CUevent *out,unsigned flags) {
    ENTER;CURRENT(x);if(flags&~7u)WRONG("unknown flags");
    CUevent e=event_new(x);if(e)*out=e;LEAVE(e?CUDA_SUCCESS:CUDA_ERROR_OUT_OF_MEMORY);
}
static CUresult record(const char *function,CUevent e,CUstream s) {
    if(!e || e->magic!=EVENT || !s || s->magic!=STREAM){wrong(function,"not an event and a stream");return (CUresult)400;}
    if(e->context!=s->context){wrong(function,"event and stream are of different contexts");return (CUresult)400;}
    e->stream=s;e->number=s->given;return CUDA_SUCCESS;
}
EXPORT CUresult cuEventRecord(CUevent e,CUstream s) {
    ENTER;CURRENT(x);
    if(plan.fail_records>0){plan.fail_records--;LEAVE(CUDA_ERROR_OUT_OF_MEMORY);}
    LEAVE(record(__func__,e,s));
}
EXPORT CUresult cuEventQuery(CUevent e) {
    ENTER;CURRENT(x);
    if(!e || e->magic!=EVENT){WRONG("not an event");LEAVE(400);}
    if(e->context->error)LEAVE(e->context->error);
    if(!e->stream)LEAVE(CUDA_SUCCESS);
    advance(e->stream);LEAVE(e->stream->done>=e->number?CUDA_SUCCESS:CUDA_ERROR_NOT_READY);
}
EXPORT CUresult cuEventDestroy_v2(CUevent e) {
    ENTER;CURRENT(x);
    if(!e || e->magic!=EVENT){WRONG("not an event");LEAVE(400);}
    event_end(e);LEAVE(CUDA_SUCCESS);
}
EXPORT CUresult cuGetErrorName(CUresult r,const char **name) {
    *name=(unsigned)r==803?"CUDA_ERROR_SYSTEM_DRIVER_MISMATCH":"CUDA_ERROR_UNKNOWN";return CUDA_SUCCESS;
}

/* --- nvml.h ---------------------------------------------------------------------- */
#define MANAGED(answer) nvmlReturn_t a_=(nvmlReturn_t)(answer);(void)pthread_mutex_unlock(&lock);return a_
static struct nvmlDevice_st {int device;} handles[MOCK_DEVICES]={{0},{1},{2}};
EXPORT nvmlReturn_t nvmlInit_v2(void){ENTER;if(!plan.management_error)managed++;MANAGED(plan.management_error);}
EXPORT nvmlReturn_t nvmlShutdown(void){ENTER;int bad=managed<=0;if(!bad)managed--;MANAGED(bad);}
EXPORT nvmlReturn_t nvmlDeviceGetHandleByUUID(const char *text,nvmlDevice_t *out) {
    ENTER;int found=6;
    for(int d=0;d<plan.devices;d++) {
        char b[16],want[48];identify(b,d);int n=snprintf(want,sizeof(want),"GPU-");
        for(int i=0;i<16;i++)n+=snprintf(want+n,sizeof(want)-(size_t)n,"%s%02x",i==4||i==6||i==8||i==10?"-":"",(unsigned char)b[i]);
        if(!strcmp(text,want) && !(plan.unknown_to_management>>d&1)){*out=&handles[d];found=0;}
    }
    MANAGED(managed?found:1);
}
EXPORT nvmlReturn_t nvmlDeviceGetMemoryInfo(nvmlDevice_t h,nvmlMemory_t *m) {
    ENTER;const int d=h->device;
    /* Somebody else uses some of it as well. */
    m->total=KIND[d].bytes;m->used=used[d]+(UINT64_C(512)<<20);m->free=m->total-m->used;
    MANAGED(!managed?1:plan.gone>>d&1?15:0);
}
EXPORT nvmlReturn_t nvmlDeviceGetUtilizationRates(nvmlDevice_t h,nvmlUtilization_t *u) {
    ENTER;u->gpu=(unsigned)(25*(h->device+1));u->memory=1;MANAGED(managed?0:1);
}
EXPORT nvmlReturn_t nvmlDeviceGetPciInfo_v3(nvmlDevice_t h,nvmlPciInfo_t *p) {
    ENTER;memset(p,0,sizeof(*p));p->pciDeviceId=KIND[h->device].pci;MANAGED(managed?0:1);
}

/* --- for the test ------------------------------------------------------------------ */
#define LOCKED(...) do{(void)pthread_mutex_lock(&lock);__VA_ARGS__;(void)pthread_mutex_unlock(&lock);}while(0)
static void set_plan(const mock_cuda_plan *p){LOCKED(plan=*p);}
static void get_state(mock_cuda_state *s){LOCKED(*s=state);}
static void breaks(int d,int error) {
    LOCKED({for(int i=0;i<MANY;i++)if(streams[i] && streams[i]->context->device==d)streams[i]->context->error=error;
        if(primary[d].magic==CONTEXT)primary[d].error=error;});
}
static int get_depth(void){return depth;}
static void *get_current(void){return depth?stack[depth-1]:NULL;}
static void *context_create(int d) {
    struct CUctx_st *x=calloc(1,sizeof(*x));
    if(x)LOCKED({*x=(struct CUctx_st){CONTEXT,d,0,1,NULL};state.contexts++;});
    return x;
}
/* Its things go with it, as the documentation has it; the handle stays recognisable. */
static struct CUctx_st *graves[MANY];
static void context_destroy(void *p) {
    struct CUctx_st *x=p;
    LOCKED({
        context_end(__func__,x,1);state.contexts--;
        for(int i=0;i<MANY;i++)if(!graves[i]){graves[i]=x;break;}
    });
}
static void *make_stream(void *x){void *s;LOCKED(s=stream_new(x));return s;}
static void end_stream(void *s){LOCKED(stream_end(s));}
static void do_work(void *s,uint64_t ns){LOCKED((void)submit(s,NULL,NULL,0,ns));}
static void *make_event(void *x){void *e;LOCKED(e=event_new(x));return e;}
static void record_event(void *e,void *s){LOCKED((void)record(__func__,e,s));}
static void end_event(void *e){LOCKED(event_end(e));}
static uint64_t make_memory(void *x,uint64_t n){uint64_t at=0;LOCKED((void)take(x,&at,(size_t)n,0));return at;}
static void end_memory(void *x,uint64_t at){LOCKED((void)give(__func__,x,at,0));}
EXPORT const mock_cuda_calls *mock_cuda_control(void) {
    static const mock_cuda_calls calls={set_plan,get_state,breaks,get_depth,get_current,context_create,context_destroy,
        make_stream,end_stream,do_work,make_event,record_event,end_event,make_memory,end_memory};
    return &calls;
}
