/* The CUDA adapter. No call of the driver is made with the adapter's lock held but the
 * one that retains a primary context. */
#define _POSIX_C_SOURCE 200809L
#include "aios/backends/cuda.h"
#include "../library.h"
#include "cuda_api.h"
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STREAM_FENCE (UINT64_C(1)<<32)     /* in word[1] of a fence: word[0] is a stream */
#define FUNCTION(name,symbol,arguments) CUresult (*name) arguments;
typedef struct {AIOS_CUDA_DRIVER(FUNCTION,FUNCTION)} driver;
#undef FUNCTION
#define FUNCTION(name,symbol,arguments) nvmlReturn_t (*name) arguments;
typedef struct {AIOS_CUDA_MANAGEMENT(FUNCTION)} management;
#undef FUNCTION
typedef struct {
    CUdevice handle;
    aios_device_info info;
    uint32_t major,minor,addressing;
    nvmlDevice_t measured;                 /* NULL: not known to the management library */
    CUcontext context;                     /* under the lock; NULL: none yet */
    int lent,retained;
    atomic_uint broken,epoch,streams,allocations,events;
} device;
struct aios_cuda {
    driver cu;management ml;
    int managed;                           /* ml works */
    pthread_mutex_t lock;
    int version;
    uint32_t count;
    device *devices;
};

/* --- libraries --------------------------------------------------------------- */
static int say(char *why,size_t size,const char *format,const char *what,int code) {
    if(why && size)(void)snprintf(why,size,format,what,code);
    return AIOS_REFUSED;
}
/* POSIX has dlsym answer an object pointer for functions as well. */
static void *symbol(void *library,const char *name){return dlsym(library,name);}
static int load_driver(driver *table,const char *name,char *why,size_t size) {
    void *library=dlopen(name,RTLD_NOW|RTLD_LOCAL|RTLD_NODELETE);
    if(!library)return say(why,size,"%s cannot be loaded: no NVIDIA driver is installed",name,0);
    const char *missing=NULL;void *f;
#define OPTIONAL(field,symbol_,arguments) f=symbol(library,#symbol_);memcpy(&table->field,&f,sizeof(f));
#define REQUIRED(field,symbol_,arguments) OPTIONAL(field,symbol_,arguments) if(!f && !missing)missing=#symbol_;
    AIOS_CUDA_DRIVER(REQUIRED,OPTIONAL)
    if(!table->uuid && !table->uuid2 && !missing)missing="cuDeviceGetUuid";
    if(missing)return say(why,size,"the driver is too old: it has no %s",missing,0);
    return AIOS_OK;
}
#undef REQUIRED
static int load_management(management *table,const char *name) {
    void *library=dlopen(name,RTLD_NOW|RTLD_LOCAL|RTLD_NODELETE);
    int missing=0;void *f;
    if(!library)return 0;
#define REQUIRED(field,symbol_,arguments) OPTIONAL(field,symbol_,arguments) missing|=!f;
    AIOS_CUDA_MANAGEMENT(REQUIRED)
#undef REQUIRED
#undef OPTIONAL
    return !missing && table->init()==NVML_SUCCESS;
}

/* --- answers ------------------------------------------------------------------ */
/* After these a context answers nothing else any more, and what it was doing has ended:
   "leaves the process in an inconsistent state and any further CUDA work will return the
   same error". Its memory and streams are worth nothing. */
static int fatal(CUresult r) {
    return r==CUDA_ERROR_DEINITIALIZED || r==CUDA_ERROR_ECC_UNCORRECTABLE || r==CUDA_ERROR_NVLINK_UNCORRECTABLE || (unsigned)r==AIOS_CUDA_CONTAINED ||
        r==CUDA_ERROR_ILLEGAL_ADDRESS || r==CUDA_ERROR_LAUNCH_TIMEOUT || r==CUDA_ERROR_CONTEXT_IS_DESTROYED ||
        r==CUDA_ERROR_ASSERT || (r>=CUDA_ERROR_HARDWARE_STACK_ERROR && r<=CUDA_ERROR_LAUNCH_FAILED) ||
        (unsigned)r==AIOS_CUDA_TENSOR_MEMORY_LEAK;
}
static int answer(device *v,CUresult r) {
    if(r==CUDA_SUCCESS)return AIOS_OK;
    if(fatal(r)){atomic_store(&v->broken,1);return AIOS_LOST;}
    if(r==CUDA_ERROR_OUT_OF_MEMORY)return AIOS_NOMEM;
    if(r==CUDA_ERROR_NOT_SUPPORTED || r==CUDA_ERROR_PEER_ACCESS_UNSUPPORTED)return AIOS_REFUSED;
    return AIOS_CUDA_ERROR(r);
}

/* --- contexts ----------------------------------------------------------------- */
static int context_of(aios_cuda *c,device *v,CUcontext *out) {
    CUresult r=CUDA_SUCCESS;
    if(pthread_mutex_lock(&c->lock)!=0)return AIOS_INTERNAL;
    if(!v->context && (r=c->cu.retain(&v->context,v->handle))==CUDA_SUCCESS)v->retained=1;
    *out=r==CUDA_SUCCESS?v->context:NULL;
    if(r!=CUDA_SUCCESS)v->context=NULL;
    (void)pthread_mutex_unlock(&c->lock);
    return answer(v,r);
}
/* Makes the device's context current, on top of whatever the thread has. */
static int push(aios_cuda *c,device *v,CUcontext x) {
    CUresult r=c->cu.push(x);
    if(r==CUDA_ERROR_INVALID_CONTEXT){atomic_store(&v->broken,1);return AIOS_LOST;}   /* destroyed by its owner */
    return answer(v,r);
}
static int enter(aios_cuda *c,device *v) {
    CUcontext x;
    if(atomic_load(&v->broken))return AIOS_LOST;
    const int rc=context_of(c,v,&x);
    return rc==AIOS_OK?push(c,v,x):rc;
}
static void leave(aios_cuda *c){CUcontext x;(void)c->cu.pop(&x);}
/* A stream of the application's may belong to another context of the device. */
static int enter_stream(aios_cuda *c,device *v,CUstream stream) {
    int rc=enter(c,v);
    CUcontext x,own;
    if(rc!=AIOS_OK || !stream)return rc;
    rc=answer(v,c->cu.stream_context(stream,&x));
    if(rc==AIOS_OK && (rc=context_of(c,v,&own))==AIOS_OK && x!=own){leave(c);return push(c,v,x);}
    if(rc!=AIOS_OK)leave(c);
    return rc;
}

/* --- the table of functions ----------------------------------------------------- */
#define C ((aios_cuda*)context)
#define DEVICE(n) device *v;if((n)>=C->count)return AIOS_INVALID;v=&C->devices[n]
static CUstream stream_of(aios_native n){return (CUstream)(uintptr_t)n.word[0];}
static CUevent event_of(aios_native n){return (CUevent)(uintptr_t)n.word[0];}
static aios_native native(uint64_t first,uint64_t second){return (aios_native){{first,second}};}

static int count(void *context,uint32_t *n){*n=C->count;return AIOS_OK;}
static int describe(void *context,uint32_t i,aios_device_info *out){DEVICE(i);*out=v->info;return AIOS_OK;}
static int sample(void *context,uint32_t i,aios_device_sample *out) {
    DEVICE(i);
    memset(out,0,sizeof(*out));
    out->state=AIOS_DEVICE_AVAILABLE;out->pressure=AIOS_PRESSURE_UNKNOWN;out->epoch=atomic_load(&v->epoch);
    if(v->measured) {
        nvmlMemory_t m;nvmlUtilization_t u;
        nvmlReturn_t r=C->ml.memory(v->measured,&m);
        if(r==NVML_ERROR_GPU_IS_LOST)atomic_store(&v->broken,1);
        if(r==NVML_ERROR_RESET_REQUIRED){out->state=AIOS_DEVICE_UNAVAILABLE;out->health=AIOS_HEALTH_FAILED;}
        if(r==NVML_SUCCESS) {
            out->health=AIOS_HEALTH_GOOD;
            out->available_bytes[0]=m.free;out->available_known=1;
            if(C->ml.utilization(v->measured,&u)==NVML_SUCCESS && u.gpu<=100){out->load_permille=u.gpu*10;out->known=AIOS_KNOWN_LOAD;}
        }
    }
    if(!out->available_known && out->state==AIOS_DEVICE_AVAILABLE && !atomic_load(&v->broken)) {
        /* The driver knows as well, but only in a context; none is made for this. */
        CUcontext x=NULL;size_t left=0,total=0;
        if(pthread_mutex_lock(&C->lock)!=0)return AIOS_INTERNAL;
        x=v->context;(void)pthread_mutex_unlock(&C->lock);
        if(x && push(C,v,x)==AIOS_OK) {
            const int rc=answer(v,C->cu.info(&left,&total));leave(C);
            if(rc==AIOS_OK){out->available_bytes[0]=left;out->available_known=1;}
        }
    }
    if(atomic_load(&v->broken)){memset(out,0,sizeof(*out));out->state=AIOS_DEVICE_GONE;out->health=AIOS_HEALTH_FAILED;}
    return AIOS_OK;
}
static int allocate(void *context,uint32_t i,uint32_t domain,uint64_t bytes,uint64_t alignment,aios_native *out,void **host) {
    DEVICE(i);
    CUdeviceptr at=0;void *p=NULL;
    *host=NULL;*out=native(0,0);
    if(domain>=v->info.domains || bytes>SIZE_MAX)return AIOS_INVALID;
    const int pinned=v->info.domain[domain].kind==AIOS_DOMAIN_PINNED;
    int rc=enter(C,v);if(rc!=AIOS_OK)return rc;
    rc=answer(v,pinned?C->cu.alloc_host(&p,(size_t)bytes):C->cu.alloc(&at,(size_t)bytes));
    if(rc==AIOS_OK && pinned)at=(CUdeviceptr)(uintptr_t)p;       /* the same address for the device: addressing */
    if(rc==AIOS_OK && alignment && at%alignment) {
        /* The driver promises no more than what any variable needs, and cannot be asked for it. */
        (void)(pinned?C->cu.free_host(p):C->cu.free(at));rc=AIOS_REFUSED;
    }
    leave(C);
    if(rc==AIOS_OK){*out=native(at,0);*host=p;atomic_fetch_add(&v->allocations,1);}
    return rc;
}
static void release(void *context,uint32_t i,uint32_t domain,aios_native memory,uint64_t bytes) {
    (void)bytes;
    if(i>=C->count)return;
    device *v=&C->devices[i];
    /* In a broken context nothing can be freed; the driver does it with the context. */
    if(enter(C,v)==AIOS_OK) {
        (void)(v->info.domain[domain].kind==AIOS_DOMAIN_PINNED?C->cu.free_host((void*)(uintptr_t)memory.word[0]):C->cu.free(memory.word[0]));
        leave(C);
    }
    atomic_fetch_sub(&v->allocations,1);
}
static int queue_create(void *context,uint32_t i,uint32_t engine,aios_native *out) {
    DEVICE(i);
    CUstream s=NULL;
    if(engine)return AIOS_INVALID;
    int rc=enter(C,v);if(rc!=AIOS_OK)return rc;
    rc=answer(v,C->cu.stream_create(&s,CU_STREAM_NON_BLOCKING));
    leave(C);
    if(rc==AIOS_OK){*out=native((uintptr_t)s,0);atomic_fetch_add(&v->streams,1);}
    return rc;
}
static void queue_destroy(void *context,uint32_t i,aios_native queue) {
    if(i>=C->count)return;
    device *v=&C->devices[i];
    if(enter(C,v)==AIOS_OK){(void)C->cu.stream_destroy(stream_of(queue));leave(C);}
    atomic_fetch_sub(&v->streams,1);
}
/* Word[1] of a fence that was made here: what went wrong when it was submitted, below; that
   it is counted, above. */
#define COUNTED (UINT64_C(1)<<33)
static aios_native fence_named(CUevent e,int32_t code){return native((uintptr_t)e,COUNTED|(uint32_t)code);}
static int peer(void *context,uint32_t from,uint32_t to) {
    int can=0;
    if(from>=C->count || to>=C->count)return AIOS_INVALID;
    if(from==to)return AIOS_OK;
    return C->cu.peer(&can,C->devices[from].handle,C->devices[to].handle)==CUDA_SUCCESS && can?AIOS_OK:AIOS_REFUSED;
}
typedef struct {void *host;CUdeviceptr memory;} place;
static place place_of(const aios_cuda *c,const aios_copy_end *e) {
    if(e->host)return (place){(char*)e->host+e->offset,0};
    const uint64_t at=e->memory.word[0]+e->offset;
    if(c->devices[e->device].info.domain[e->domain].kind==AIOS_DOMAIN_PINNED)return (place){(void*)(uintptr_t)at,0};
    return (place){NULL,at};
}
static int one_copy(aios_cuda *c,device *v,CUstream s,const aios_backend_copy *k) {
    const place from=place_of(c,&k->from),to=place_of(c,&k->to);
    const size_t n=(size_t)k->bytes;
    if(from.host && to.host)return AIOS_INVALID;             /* nothing for a device to do */
    if(from.host)return answer(v,c->cu.to_device(to.memory,from.host,n,s));
    if(to.host)return answer(v,c->cu.to_host(to.host,from.memory,n,s));
    if(k->from.device==k->to.device)return answer(v,c->cu.within(to.memory,from.memory,n,s));
    /* Without a direct way the driver would go through the memory of the host by itself. */
    if(peer(c,k->to.device,k->from.device)!=AIOS_OK)return AIOS_REFUSED;
    CUcontext source,target;
    int rc=context_of(c,&c->devices[k->from.device],&source);
    if(rc==AIOS_OK)rc=context_of(c,&c->devices[k->to.device],&target);
    return rc==AIOS_OK?answer(v,c->cu.between(to.memory,target,from.memory,source,n,s)):rc;
}
static int copy(void *context,uint32_t i,aios_native queue,const aios_backend_copy *k,uint32_t n,aios_native *fence) {
    DEVICE(i);
    CUevent e=NULL;const CUstream s=stream_of(queue);
    for(uint32_t j=0;j<n;j++)
        if((!k[j].from.host && (k[j].from.device>=C->count || k[j].from.domain>=C->devices[k[j].from.device].info.domains)) ||
           (!k[j].to.host && (k[j].to.device>=C->count || k[j].to.domain>=C->devices[k[j].to.device].info.domains)))return AIOS_INVALID;
    int rc=enter_stream(C,v,s);if(rc!=AIOS_OK)return rc;
    rc=answer(v,C->cu.event_create(&e,CU_EVENT_DISABLE_TIMING));
    uint32_t done=0;
    while(rc==AIOS_OK && done<n && (rc=one_copy(C,v,s,&k[done]))==AIOS_OK)done++;
    if(rc==AIOS_LOST || (rc!=AIOS_OK && !done)){if(e)(void)C->cu.event_destroy(e);leave(C);return rc;}
    /* Some copies are on their way: whatever else went wrong, they have to end first. */
    /* As the end of a fence AIOS_REFUSED would mean that they were dropped. */
    const int32_t code=rc==AIOS_REFUSED?AIOS_CUDA_ERROR(CUDA_ERROR_NOT_SUPPORTED):rc;
    rc=answer(v,C->cu.event_record(e,s));
    if(rc==AIOS_OK){*fence=fence_named(e,code);atomic_fetch_add(&v->events,1);}
    else {
        (void)C->cu.event_destroy(e);
        /* No event will tell: the whole stream has to run empty. */
        if(rc!=AIOS_LOST){*fence=native(queue.word[0],STREAM_FENCE|(uint32_t)code);rc=AIOS_OK;}
    }
    leave(C);
    return rc;
}
static int fence_query(void *context,uint32_t i,aios_native fence) {
    DEVICE(i);
    const int32_t code=(int32_t)(uint32_t)(fence.word[1]&UINT32_MAX);
    if(enter(C,v)!=AIOS_OK)return atomic_load(&v->broken)?AIOS_LOST:AIOS_BUSY;
    const CUresult r=fence.word[1]&STREAM_FENCE?C->cu.stream_query(stream_of(fence)):C->cu.event_query(event_of(fence));
    leave(C);
    if(r==CUDA_SUCCESS)return code;
    if(r==CUDA_ERROR_NOT_READY)return AIOS_BUSY;
    if(fatal(r)){atomic_store(&v->broken,1);return AIOS_LOST;}
    return AIOS_CUDA_ERROR(r);
}
static void fence_free(void *context,uint32_t i,aios_native fence) {
    if(i>=C->count || fence.word[1]&STREAM_FENCE)return;
    device *v=&C->devices[i];
    if(enter(C,v)==AIOS_OK){(void)C->cu.event_destroy(event_of(fence));leave(C);}
    if(fence.word[1]&COUNTED)atomic_fetch_sub(&v->events,1);
}
#undef DEVICE
#undef C

/* --- the adapter itself ---------------------------------------------------------- */
static int find(aios_cuda *c,uint32_t i) {
    device *v=&c->devices[i];aios_device_info *f=&v->info;
    CUuuid id;size_t total=0;int integrated=0,addressing=0,major=0,minor=0;
    if(c->cu.get(&v->handle,(int)i)!=CUDA_SUCCESS || c->cu.name(f->name,(int)sizeof(f->name),v->handle)!=CUDA_SUCCESS ||
       c->cu.total(&total,v->handle)!=CUDA_SUCCESS ||
       (c->cu.uuid2?c->cu.uuid2(&id,v->handle):c->cu.uuid(&id,v->handle))!=CUDA_SUCCESS)return AIOS_INTERNAL;
    f->name[sizeof(f->name)-1]=0;
    (void)c->cu.attribute(&integrated,CU_DEVICE_ATTRIBUTE_INTEGRATED,v->handle);
    (void)c->cu.attribute(&addressing,CU_DEVICE_ATTRIBUTE_UNIFIED_ADDRESSING,v->handle);
    (void)c->cu.attribute(&major,CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR,v->handle);
    (void)c->cu.attribute(&minor,CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR,v->handle);
    v->major=(uint32_t)major;v->minor=(uint32_t)minor;v->addressing=addressing==1;
    memcpy(f->identity,id.bytes,16);f->known=AIOS_KNOWN_IDENTITY;
    f->device_class=integrated==1?AIOS_DEVICE_INTEGRATED:AIOS_DEVICE_DISCRETE;
    f->unified=integrated==1?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO;
    f->cancellation=AIOS_SUPPORT_NO;f->synchronization=AIOS_SYNC_QUERY;
    f->domains=1;f->domain[0].kind=integrated==1?AIOS_DOMAIN_UNIFIED:AIOS_DOMAIN_DEVICE;
    f->domain[0].known=AIOS_KNOWN_TOTAL;f->domain[0].total_bytes=total;f->domain[0].host_access=AIOS_SUPPORT_NO;
    if(v->addressing){f->domains=2;f->domain[1].kind=AIOS_DOMAIN_PINNED;f->domain[1].host_access=AIOS_SUPPORT_YES;}
    /* Every stream takes everything; how many there may be is not said. */
    f->engines=1;f->engine[0].kinds=AIOS_QUEUE_COMPUTE|AIOS_QUEUE_TRANSFER;
    f->peer_transfers=AIOS_SUPPORT_NO;
    atomic_store(&v->epoch,1);
    if(c->managed) {
        /* By UUID: the two libraries need not number devices alike. */
        const unsigned char *b=f->identity;char text[64];nvmlPciInfo_t pci;
        for(int mig=0;mig<2 && !v->measured;mig++) {
            (void)snprintf(text,sizeof(text),"%s-%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",mig?"MIG":"GPU",
                b[0],b[1],b[2],b[3],b[4],b[5],b[6],b[7],b[8],b[9],b[10],b[11],b[12],b[13],b[14],b[15]);
            if(c->ml.by_uuid(text,&v->measured)!=NVML_SUCCESS)v->measured=NULL;
        }
        if(v->measured && c->ml.pci(v->measured,&pci)==NVML_SUCCESS) {
            f->vendor_id=pci.pciDeviceId&0xffff;f->product_id=pci.pciDeviceId>>16;f->known|=AIOS_KNOWN_VENDOR;
        }
    }
    return AIOS_OK;
}
int aios_cuda_create(const aios_cuda_config *config,aios_cuda **out,char *why,size_t size) {
    if(out)*out=NULL;
    if(why && size)*why=0;
    if(!out)return AIOS_INVALID;
    aios_cuda *c=calloc(1,sizeof(*c));if(!c)return AIOS_NOMEM;
    int rc=load_driver(&c->cu,config && config->driver?config->driver:"libcuda.so.1",why,size),n=0;
    if(rc!=AIOS_OK){free(c);return rc;}
    CUresult r=c->cu.init(0);
    if(r==CUDA_SUCCESS)r=c->cu.count(&n);
    if(r!=CUDA_SUCCESS || n<=0) {
        const char *name=NULL;
        if(r==CUDA_SUCCESS || r==CUDA_ERROR_NO_DEVICE)rc=say(why,size,"the driver has found no device%s","",0);
        else {
            if(!c->cu.error_name || c->cu.error_name(r,&name)!=CUDA_SUCCESS || !name)name="an error";
            rc=say(why,size,"the driver does not start: %s (%d)",name,(int)r);
        }
        free(c);return rc;
    }
    (void)c->cu.version(&c->version);
    if(n>64)n=64;                              /* as many as an aios_devices has */
    c->devices=calloc((size_t)n,sizeof(*c->devices));
    if(!c->devices || pthread_mutex_init(&c->lock,NULL)!=0){free(c->devices);free(c);return AIOS_NOMEM;}
    const char *second=config && config->management?config->management:"libnvidia-ml.so.1";
    c->managed=*second && load_management(&c->ml,second);
    c->count=(uint32_t)n;
    for(uint32_t i=0;i<c->count;i++)if(find(c,i)!=AIOS_OK) {
        (void)say(why,size,"device %s%d cannot be asked","",(int)i);
        (void)aios_cuda_destroy(c);return AIOS_REFUSED;
    }
    for(uint32_t i=0;i<c->count;i++)for(uint32_t k=0;k<c->count;k++)
        if(i!=k && peer(c,i,k)==AIOS_OK)c->devices[i].info.peer_transfers=AIOS_SUPPORT_YES;
    *out=c;return AIOS_OK;
}
static int in_use(const device *v){return atomic_load(&v->streams) || atomic_load(&v->allocations) || atomic_load(&v->events);}
int aios_cuda_destroy(aios_cuda *c) {
    if(!c)return AIOS_INVALID;
    for(uint32_t i=0;i<c->count;i++)if(in_use(&c->devices[i]))return AIOS_BUSY;
    /* A primary context that has broken is released like any other: that is only a count. */
    for(uint32_t i=0;i<c->count;i++)if(c->devices[i].retained)(void)c->cu.release(c->devices[i].handle);
    if(c->managed)(void)c->ml.shutdown();
    (void)pthread_mutex_destroy(&c->lock);
    free(c->devices);free(c);
    return AIOS_OK;
}
int aios_cuda_backend(aios_cuda *c,aios_backend *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!c || !out)return AIOS_INVALID;
    /* Not offered: waiting, because the driver's has no time limit; a call at completion,
       because the driver leaves it out when a context breaks, which is when it matters. */
    *out=(aios_backend){.size=sizeof(*out),.version=AIOS_BACKEND_VERSION,.name="cuda",.context=c,.count=count,
        .describe=describe,.sample=sample,.allocate=allocate,.free=release,.queue_create=queue_create,
        .queue_destroy=queue_destroy,.copy=copy,.peer=peer,.fence_query=fence_query,.fence_free=fence_free};
    return AIOS_OK;
}
int aios_cuda_lend_context(aios_cuda *c,uint32_t i,void *lent) {
    if(!c || i>=c->count || !lent)return AIOS_INVALID;
    device *v=&c->devices[i];CUdevice of=-1;
    if(in_use(v))return AIOS_BUSY;
    if(c->cu.push(lent)!=CUDA_SUCCESS)return AIOS_REFUSED;
    const CUresult r=c->cu.device(&of);leave(c);
    if(r!=CUDA_SUCCESS || of!=v->handle)return AIOS_REFUSED;
    if(pthread_mutex_lock(&c->lock)!=0)return AIOS_INTERNAL;
    if(v->retained)(void)c->cu.release(v->handle);
    v->retained=0;v->context=lent;v->lent=1;
    /* What the old context held is not in this one. */
    if(atomic_exchange(&v->broken,0))atomic_fetch_add(&v->epoch,1);
    (void)pthread_mutex_unlock(&c->lock);
    return AIOS_OK;
}
int aios_cuda_describe(aios_cuda *c,uint32_t i,aios_cuda_device *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!c || i>=c->count || !out)return AIOS_INVALID;
    device *v=&c->devices[i];
    out->handle=v->handle;out->compute_major=v->major;out->compute_minor=v->minor;out->driver_version=(uint32_t)c->version;
    out->measured=v->measured!=NULL;out->broken=atomic_load(&v->broken);
    out->streams=atomic_load(&v->streams);out->allocations=atomic_load(&v->allocations);out->events=atomic_load(&v->events);
    if(pthread_mutex_lock(&c->lock)!=0)return AIOS_INTERNAL;
    out->lent=(uint32_t)v->lent;out->active=v->context!=NULL;
    (void)pthread_mutex_unlock(&c->lock);
    return AIOS_OK;
}
int aios_cuda_context(aios_cuda *c,uint32_t i,void **out) {
    if(out)*out=NULL;
    if(!c || i>=c->count || !out)return AIOS_INVALID;
    if(atomic_load(&c->devices[i].broken))return AIOS_LOST;
    CUcontext x;const int rc=context_of(c,&c->devices[i],&x);
    if(rc==AIOS_OK)*out=x;
    return rc;
}
int aios_cuda_mark(aios_cuda *c,uint32_t i,aios_native queue,aios_native *fence) {
    if(!c || i>=c->count || !fence)return AIOS_INVALID;
    device *v=&c->devices[i];CUevent e=NULL;const CUstream s=stream_of(queue);
    int rc=enter_stream(c,v,s);if(rc!=AIOS_OK)return rc;
    rc=answer(v,c->cu.event_create(&e,CU_EVENT_DISABLE_TIMING));
    if(rc==AIOS_OK && (rc=answer(v,c->cu.event_record(e,s)))!=AIOS_OK)(void)c->cu.event_destroy(e);
    leave(c);
    if(rc==AIOS_OK){*fence=fence_named(e,0);atomic_fetch_add(&v->events,1);}
    return rc;
}

/* --- by name ------------------------------------------------------------------------ */
static int library_open(const char *options,void **adapter,aios_backend *table,char *why,size_t size) {
    static const char *const keys[]={"driver","management"};
    const char *value[2];char copy[1024];aios_cuda *c=NULL;
    int rc=aios_backend_options(options,keys,2,value,copy,sizeof(copy),why,size);
    if(rc==AIOS_OK)rc=aios_cuda_create(&(aios_cuda_config){.driver=value[0],.management=value[1]},&c,why,size);
    if(rc==AIOS_OK)(void)aios_cuda_backend(c,table);
    *adapter=c;return rc;
}
static int library_close(void *adapter){return aios_cuda_destroy(adapter);}
AIOS_BACKEND_LIBRARY("cuda",library_open,library_close)
