/* The Vulkan adapter. Order of locks: that of a device, that of a queue, that of the
 * application around its own queue. */
#define _POSIX_C_SOURCE 200809L
#include "aios/backends/vulkan.h"
#include "../library.h"
#include "vulkan_api.h"
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define QUEUES 8                           /* taken of one family */
#define FAMILIES AIOS_DEVICE_ENGINES
#define OURS UINT64_MAX                    /* word[1] of a fence whose word[0] is a submission */
#define FIELD(name) PFN_##name name;
typedef struct {AIOS_VULKAN_INSTANCE(FIELD)} instance_calls;
typedef struct {AIOS_VULKAN_DEVICE(FIELD,FIELD)} device_calls;
#undef FIELD

typedef struct queue queue;
/* One submission. Kept with its command buffer and its fence for the next one. */
typedef struct submission {
    struct submission *next;               /* of those that are free */
    queue *queue;
    VkCommandBuffer commands;
    VkFence fence;                         /* without timelines */
    uint64_t value;                        /* with them */
} submission;
struct queue {
    pthread_mutex_t lock;
    VkQueue queue;uint32_t engine,index,family;
    int wrapped;aios_vulkan_queue own;     /* of the application's */
    VkCommandPool pool;
    VkSemaphore timeline;uint64_t value;   /* the last one submitted */
    submission *free;uint32_t out;
};
typedef struct {uint32_t heap;VkMemoryPropertyFlags need,like,avoid;} domain;
typedef struct {
    VkPhysicalDevice physical;
    aios_device_info info;aios_vulkan_device about;
    VkPhysicalDeviceMemoryProperties memory;
    domain domain[2];
    uint32_t available[FAMILIES];          /* queues per engine */
    uint32_t shares,share[FAMILIES];       /* families that use the buffers */
    int portability;
    pthread_mutex_t lock;
    VkDevice logical;device_calls vk;      /* under the lock while it is made or replaced */
    uint32_t busy;                         /* calls and things that use it */
    uint32_t taken[FAMILIES];              /* bit n: queue n */
    atomic_uint broken,epoch,queues,allocations,submissions;
} device;
struct aios_vulkan {
    VkInstance instance;instance_calls vk;
    uint32_t api,count;
    device *devices;
};

/* --- answers ------------------------------------------------------------------------ */
static int say(char *why,size_t size,const char *format,const char *what,int code) {
    if(why && size)(void)snprintf(why,size,format,what,code);
    return AIOS_REFUSED;
}
static int answer(device *v,VkResult r) {
    if(r==VK_SUCCESS)return AIOS_OK;
    if(r==VK_ERROR_DEVICE_LOST){if(v)atomic_store(&v->broken,1);return AIOS_LOST;}
    if(r==VK_ERROR_OUT_OF_HOST_MEMORY || r==VK_ERROR_OUT_OF_DEVICE_MEMORY || r==VK_ERROR_TOO_MANY_OBJECTS)return AIOS_NOMEM;
    return AIOS_VULKAN_ERROR(r);
}

/* --- the logical device -------------------------------------------------------------- */
static int find_device_calls(const aios_vulkan *c,VkDevice d,device_calls *out) {
    int missing=0;
#define OPTIONAL(name) out->name=(PFN_##name)c->vk.vkGetDeviceProcAddr(d,#name);
#define REQUIRED(name) OPTIONAL(name) missing|=!out->name;
    AIOS_VULKAN_DEVICE(REQUIRED,OPTIONAL)
#undef REQUIRED
#undef OPTIONAL
    return missing?AIOS_REFUSED:AIOS_OK;
}
static int make_device(aios_vulkan *c,device *v) {
    static const float same[QUEUES]={1,1,1,1,1,1,1,1};
    VkDeviceQueueCreateInfo q[FAMILIES];const char *extensions[2];uint32_t n=0;
    for(uint32_t i=0;i<v->info.engines;i++)
        q[i]=(VkDeviceQueueCreateInfo){.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex=v->about.family[i],.queueCount=v->available[i],.pQueuePriorities=same};
    if(v->about.import_alignment)extensions[n++]=VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    if(v->portability)extensions[n++]="VK_KHR_portability_subset";
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,
        .timelineSemaphore=VK_TRUE};
    VkDeviceCreateInfo info={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.pNext=v->about.timeline?&timeline:NULL,
        .queueCreateInfoCount=v->info.engines,.pQueueCreateInfos=q,.enabledExtensionCount=n,.ppEnabledExtensionNames=extensions};
    VkDevice d=VK_NULL_HANDLE;
    int rc=answer(v,c->vk.vkCreateDevice(v->physical,&info,NULL,&d));if(rc!=AIOS_OK)return rc;
    rc=find_device_calls(c,d,&v->vk);
    if(rc!=AIOS_OK || (v->about.timeline && !v->vk.vkWaitSemaphores)){if(v->vk.vkDestroyDevice)v->vk.vkDestroyDevice(d,NULL);return AIOS_REFUSED;}
    v->logical=d;v->about.lent=0;memset(v->taken,0,sizeof(v->taken));
    return AIOS_OK;
}
/* From here until leave() the logical device stays what it is. With 1 the call leaves
   something behind that is made of it. */
static int enter(aios_vulkan *c,device *v) {
    if(pthread_mutex_lock(&v->lock)!=0)return AIOS_INTERNAL;
    int rc=atomic_load(&v->broken)?AIOS_LOST:v->logical?AIOS_OK:make_device(c,v);
    if(rc==AIOS_OK)v->busy++;
    (void)pthread_mutex_unlock(&v->lock);
    return rc;
}
static void leave(device *v,int stays) {
    (void)pthread_mutex_lock(&v->lock);
    if(!stays)v->busy--;
    (void)pthread_mutex_unlock(&v->lock);
}
/* The lock is held. */
static void drop_device(device *v) {
    if(v->logical && !v->about.lent)v->vk.vkDestroyDevice(v->logical,NULL);
    v->logical=VK_NULL_HANDLE;
}

/* --- queues --------------------------------------------------------------------------- */
static void own_lock(queue *q){if(q->wrapped && q->own.lock)q->own.lock(q->own.user);}
static void own_unlock(queue *q){if(q->wrapped && q->own.unlock)q->own.unlock(q->own.user);}
static void end_queue(device *v,queue *q) {
    for(submission *s=q->free,*next;s;s=next){next=s->next;if(s->fence)v->vk.vkDestroyFence(v->logical,s->fence,NULL);free(s);}
    if(q->pool)v->vk.vkDestroyCommandPool(v->logical,q->pool,NULL);
    if(q->timeline)v->vk.vkDestroySemaphore(v->logical,q->timeline,NULL);
    (void)pthread_mutex_destroy(&q->lock);free(q);
}
static int begin_queue(device *v,VkQueue native,uint32_t family,queue **out) {
    queue *q=calloc(1,sizeof(*q));if(!q)return AIOS_NOMEM;
    if(pthread_mutex_init(&q->lock,NULL)!=0){free(q);return AIOS_NOMEM;}
    q->queue=native;q->family=family;
    VkCommandPoolCreateInfo pool={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT|VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,.queueFamilyIndex=family};
    int rc=answer(v,v->vk.vkCreateCommandPool(v->logical,&pool,NULL,&q->pool));
    if(rc==AIOS_OK && v->about.timeline) {
        VkSemaphoreTypeCreateInfo type={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE};
        VkSemaphoreCreateInfo semaphore={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,.pNext=&type};
        rc=answer(v,v->vk.vkCreateSemaphore(v->logical,&semaphore,NULL,&q->timeline));
    }
    if(rc!=AIOS_OK){end_queue(v,q);return rc;}
    *out=q;return AIOS_OK;
}
/* The queue is locked. */
static int take_submission(device *v,queue *q,int commands,submission **out) {
    submission *s=q->free;int rc=AIOS_OK;
    if(s)q->free=s->next;
    else if(!(s=calloc(1,sizeof(*s))))return AIOS_NOMEM;
    s->queue=q;s->next=NULL;
    if(commands && !s->commands) {
        VkCommandBufferAllocateInfo a={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=q->pool,
            .level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
        rc=answer(v,v->vk.vkAllocateCommandBuffers(v->logical,&a,&s->commands));
        if(rc!=AIOS_OK)s->commands=NULL;
    }
    if(rc==AIOS_OK && !q->timeline) {
        VkFenceCreateInfo f={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        rc=answer(v,s->fence?v->vk.vkResetFences(v->logical,1,&s->fence):v->vk.vkCreateFence(v->logical,&f,NULL,&s->fence));
    }
    if(rc!=AIOS_OK){s->next=q->free;q->free=s;return rc;}
    *out=s;return AIOS_OK;
}
/* The queue is locked. The end of it all is one more, empty submission if the work is the
   application's: what it submits is left as it is. */
static int submit(device *v,queue *q,submission *s,const VkSubmitInfo *own,uint32_t n) {
    const uint64_t value=q->value+1;
    VkTimelineSemaphoreSubmitInfo times={.sType=VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .signalSemaphoreValueCount=1,.pSignalSemaphoreValues=&value};
    VkSubmitInfo last={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.pNext=q->timeline?&times:NULL,
        .commandBufferCount=own?0:1,.pCommandBuffers=&s->commands,
        .signalSemaphoreCount=q->timeline?1:0,.pSignalSemaphores=&q->timeline};
    own_lock(q);
    VkResult r=n?v->vk.vkQueueSubmit(q->queue,n,own,VK_NULL_HANDLE):VK_SUCCESS;
    int rc=answer(v,r);
    if(rc==AIOS_OK && (rc=answer(v,v->vk.vkQueueSubmit(q->queue,1,&last,s->fence)))!=AIOS_OK && n && rc!=AIOS_LOST) {
        /* The work is under way and nothing will tell when it is done: wait for it here. */
        (void)answer(v,v->vk.vkQueueWaitIdle(q->queue));
    }
    own_unlock(q);
    if(rc==AIOS_OK){s->value=q->value=value;q->out++;atomic_fetch_add(&v->submissions,1);}
    else {s->next=q->free;q->free=s;}
    return rc;
}

/* --- the table of functions ------------------------------------------------------------- */
#define C ((aios_vulkan*)context)
#define DEVICE(n) device *v;if((n)>=C->count)return AIOS_INVALID;v=&C->devices[n]
static uint64_t number(const void *p){return (uint64_t)(uintptr_t)p;}
static aios_native native(uint64_t first,uint64_t second){return (aios_native){{first,second}};}
static queue *queue_of(aios_native n){return (queue*)(uintptr_t)n.word[0];}
static submission *submission_of(aios_native n){return (submission*)(uintptr_t)n.word[0];}
/* Handles of objects are pointers on 64-bit hosts and numbers on others. */
#define HANDLE(type,number) ((type)(uintptr_t)(number))
#define NUMBER(handle) ((uint64_t)(uintptr_t)(handle))

static int count(void *context,uint32_t *n){*n=C->count;return AIOS_OK;}
static int describe(void *context,uint32_t i,aios_device_info *out){DEVICE(i);*out=v->info;return AIOS_OK;}
static int sample(void *context,uint32_t i,aios_device_sample *out) {
    DEVICE(i);
    memset(out,0,sizeof(*out));
    /* A lost VkDevice stays lost, but another can be made of the same hardware, once nothing
       is left of the first: a device without any of the earlier contents, hence the epoch. */
    if(pthread_mutex_lock(&v->lock)!=0)return AIOS_INTERNAL;
    if(atomic_load(&v->broken) && !v->busy && !v->about.lent) {
        drop_device(v);atomic_store(&v->broken,0);atomic_fetch_add(&v->epoch,1);
    }
    (void)pthread_mutex_unlock(&v->lock);
    out->pressure=AIOS_PRESSURE_UNKNOWN;
    if(atomic_load(&v->broken)){out->state=AIOS_DEVICE_GONE;out->health=AIOS_HEALTH_FAILED;return AIOS_OK;}
    out->state=AIOS_DEVICE_AVAILABLE;out->epoch=atomic_load(&v->epoch);
    if(v->about.budget) {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT b={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
        VkPhysicalDeviceMemoryProperties2 m={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,.pNext=&b};
        C->vk.vkGetPhysicalDeviceMemoryProperties2(v->physical,&m);
        for(uint32_t k=0;k<v->info.domains;k++) {
            const uint32_t heap=v->domain[k].heap;
            /* What this process can have altogether, and what it has. */
            out->available_bytes[k]=b.heapBudget[heap]>b.heapUsage[heap]?b.heapBudget[heap]-b.heapUsage[heap]:0;
            out->available_known|=1u<<k;
        }
    }
    return AIOS_OK;
}
/* Which type of memory: in the heap, with what is needed, and most of what is liked. */
static int32_t type_for(const device *v,const domain *d,uint32_t bits) {
    int32_t best=-1;int most=-1;
    for(uint32_t t=0;t<v->memory.memoryTypeCount;t++) {
        const VkMemoryPropertyFlags f=v->memory.memoryTypes[t].propertyFlags;
        if(!(bits>>t&1) || v->memory.memoryTypes[t].heapIndex!=d->heap || (f&d->need)!=d->need ||
           f&(VK_MEMORY_PROPERTY_PROTECTED_BIT|VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT|0xc0u))continue;   /* 0xc0: coherent and uncached for debugging, needs a feature */
        const int points=((f&d->like)!=0)*2+((f&d->avoid)==0);
        if(points>most){most=points;best=(int32_t)t;}
    }
    return best;
}
static VkBufferCreateInfo buffer_info(const device *v,uint64_t bytes) {
    return (VkBufferCreateInfo){.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=bytes,
        .usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT|
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode=v->shares>1?VK_SHARING_MODE_CONCURRENT:VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount=v->shares>1?v->shares:0,.pQueueFamilyIndices=v->share};
}
static void end_memory(device *v,VkBuffer b,VkDeviceMemory m) {
    if(b)v->vk.vkDestroyBuffer(v->logical,b,NULL);
    if(m)v->vk.vkFreeMemory(v->logical,m,NULL);        /* unmaps it as well */
}
static int allocate(void *context,uint32_t i,uint32_t which,uint64_t bytes,uint64_t alignment,aios_native *out,void **host) {
    DEVICE(i);
    VkBuffer b=VK_NULL_HANDLE;VkDeviceMemory m=VK_NULL_HANDLE;void *p=NULL;
    *host=NULL;*out=native(0,0);
    if(which>=v->info.domains || !bytes)return AIOS_INVALID;
    const domain *d=&v->domain[which];
    if(bytes>v->memory.memoryHeaps[d->heap].size)return AIOS_NOMEM;
    int rc=enter(C,v);if(rc!=AIOS_OK)return rc;
    const VkBufferCreateInfo info=buffer_info(v,bytes);
    rc=answer(v,v->vk.vkCreateBuffer(v->logical,&info,NULL,&b));
    if(rc==AIOS_OK) {
        VkMemoryRequirements r;v->vk.vkGetBufferMemoryRequirements(v->logical,b,&r);
        const int32_t type=type_for(v,d,r.memoryTypeBits);
        VkMemoryAllocateInfo a={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=r.size,.memoryTypeIndex=(uint32_t)type};
        rc=type<0?AIOS_REFUSED:r.size>v->memory.memoryHeaps[d->heap].size?AIOS_NOMEM:answer(v,v->vk.vkAllocateMemory(v->logical,&a,NULL,&m));
    }
    if(rc==AIOS_OK)rc=answer(v,v->vk.vkBindBufferMemory(v->logical,b,m,0));
    if(rc==AIOS_OK && d->need&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        rc=answer(v,v->vk.vkMapMemory(v->logical,m,0,VK_WHOLE_SIZE,0,&p));
        /* On the device a buffer begins its memory and suits any alignment; an address does not. */
        if(rc==AIOS_OK && alignment && (uintptr_t)p%alignment)rc=AIOS_REFUSED;
    }
    if(rc!=AIOS_OK)end_memory(v,b,m);
    else {*out=native(NUMBER(b),NUMBER(m));*host=p;atomic_fetch_add(&v->allocations,1);}
    leave(v,rc==AIOS_OK);
    return rc;
}
static void release(void *context,uint32_t i,uint32_t which,aios_native memory,uint64_t bytes) {
    (void)which;(void)bytes;
    if(i>=C->count)return;
    device *v=&C->devices[i];
    end_memory(v,HANDLE(VkBuffer,memory.word[0]),HANDLE(VkDeviceMemory,memory.word[1]));
    atomic_fetch_sub(&v->allocations,1);leave(v,0);
}
static int queue_create(void *context,uint32_t i,uint32_t engine,aios_native *out) {
    DEVICE(i);
    if(engine>=v->info.engines)return AIOS_INVALID;
    int rc=enter(C,v);if(rc!=AIOS_OK)return rc;
    uint32_t n=0;queue *q=NULL;VkQueue raw=VK_NULL_HANDLE;
    if(pthread_mutex_lock(&v->lock)!=0){leave(v,0);return AIOS_INTERNAL;}
    while(n<v->available[engine] && v->taken[engine]>>n&1)n++;
    /* One queue of the device for each of the runtime's: sharing would make them wait for each other unseen. */
    if(v->about.lent || n==v->available[engine])rc=AIOS_REFUSED;else v->taken[engine]|=1u<<n;
    (void)pthread_mutex_unlock(&v->lock);
    if(rc!=AIOS_OK){leave(v,0);return rc;}
    v->vk.vkGetDeviceQueue(v->logical,v->about.family[engine],n,&raw);
    rc=begin_queue(v,raw,v->about.family[engine],&q);
    if(rc==AIOS_OK){q->engine=engine;q->index=n;*out=native(number(q),0);atomic_fetch_add(&v->queues,1);}
    else {(void)pthread_mutex_lock(&v->lock);v->taken[engine]&=~(1u<<n);(void)pthread_mutex_unlock(&v->lock);}
    leave(v,rc==AIOS_OK);
    return rc;
}
static void queue_destroy(void *context,uint32_t i,aios_native which) {
    if(i>=C->count)return;
    device *v=&C->devices[i];queue *q=queue_of(which);
    const uint32_t engine=q->engine,n=q->index;const int wrapped=q->wrapped;
    end_queue(v,q);
    if(!wrapped){(void)pthread_mutex_lock(&v->lock);v->taken[engine]&=~(1u<<n);(void)pthread_mutex_unlock(&v->lock);}
    atomic_fetch_sub(&v->queues,1);leave(v,0);
}
static int copy(void *context,uint32_t i,aios_native queue_,const aios_backend_copy *k,uint32_t n,aios_native *fence) {
    DEVICE(i);
    /* Copies are between buffers. Taking an address would mean another copy into a buffer
       that nobody has asked for and nobody has counted. */
    for(uint32_t j=0;j<n;j++) {
        if(k[j].from.host || k[j].to.host)return AIOS_REFUSED;
        if(k[j].from.device!=i || k[j].to.device!=i)return AIOS_INVALID;
    }
    queue *q=queue_of(queue_);submission *s=NULL;
    if(atomic_load(&v->broken))return AIOS_LOST;
    if(pthread_mutex_lock(&q->lock)!=0)return AIOS_INTERNAL;
    int rc=take_submission(v,q,1,&s);
    if(rc==AIOS_OK) {
        VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        /* After whatever was submitted to this queue before, and seen by whatever comes after
           and by the host: this is what makes one thing after the other mean something. */
        VkMemoryBarrier before={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT,
            .dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_TRANSFER_WRITE_BIT};
        VkMemoryBarrier after={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_HOST_READ_BIT|VK_ACCESS_HOST_WRITE_BIT};
        rc=answer(v,v->vk.vkBeginCommandBuffer(s->commands,&begin));
        if(rc==AIOS_OK) {
            v->vk.vkCmdPipelineBarrier(s->commands,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&before,0,NULL,0,NULL);
            for(uint32_t j=0;j<n;j++) {
                const VkBufferCopy r={k[j].from.offset,k[j].to.offset,k[j].bytes};
                v->vk.vkCmdCopyBuffer(s->commands,HANDLE(VkBuffer,k[j].from.memory.word[0]),HANDLE(VkBuffer,k[j].to.memory.word[0]),1,&r);
            }
            v->vk.vkCmdPipelineBarrier(s->commands,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT|VK_PIPELINE_STAGE_HOST_BIT,
                0,1,&after,0,NULL,0,NULL);
            rc=answer(v,v->vk.vkEndCommandBuffer(s->commands));
        }
        if(rc==AIOS_OK)rc=submit(v,q,s,NULL,0);else {s->next=q->free;q->free=s;}
    }
    (void)pthread_mutex_unlock(&q->lock);
    if(rc==AIOS_OK)*fence=native(number(s),OURS);
    return rc;
}
static VkResult reached(const device *v,uint64_t semaphore,uint64_t value) {
    uint64_t now=0;
    const VkResult r=v->vk.vkGetSemaphoreCounterValue(v->logical,HANDLE(VkSemaphore,semaphore),&now);
    return r!=VK_SUCCESS?r:now>=value?VK_SUCCESS:VK_NOT_READY;
}
static int fence_query(void *context,uint32_t i,aios_native fence) {
    DEVICE(i);
    VkResult r;submission *s=NULL;
    if(fence.word[1]==OURS) {
        s=submission_of(fence);
        r=s->fence?v->vk.vkGetFenceStatus(v->logical,s->fence):reached(v,NUMBER(s->queue->timeline),s->value);
    } else r=fence.word[1]?reached(v,fence.word[0],fence.word[1]):v->vk.vkGetFenceStatus(v->logical,HANDLE(VkFence,fence.word[0]));
    if(r==VK_NOT_READY && s && atomic_load(&v->broken)) {
        /* What was submitted to a lost device may still be running. This returns in finite time. */
        (void)pthread_mutex_lock(&s->queue->lock);own_lock(s->queue);
        const VkResult idle=v->vk.vkQueueWaitIdle(s->queue->queue);
        own_unlock(s->queue);(void)pthread_mutex_unlock(&s->queue->lock);
        if(idle==VK_SUCCESS || idle==VK_ERROR_DEVICE_LOST)r=VK_ERROR_DEVICE_LOST;
    }
    if(r==VK_NOT_READY)return AIOS_BUSY;
    if(r==VK_ERROR_DEVICE_LOST || atomic_load(&v->broken)){atomic_store(&v->broken,1);return AIOS_LOST;}
    /* Asking has failed, not the work: nothing is known, so nothing is over. */
    return r==VK_SUCCESS?AIOS_OK:AIOS_BUSY;
}
static int fence_wait(void *context,uint32_t i,const aios_native *fences,uint32_t n,uint64_t timeout) {
    DEVICE(i);
    VkSemaphore semaphore[16];uint64_t value[16];VkFence fence[16];uint32_t a=0,b=0;
    for(uint32_t k=0;k<n && k<16;k++) {
        const submission *s=fences[k].word[1]==OURS?submission_of(fences[k]):NULL;
        const uint64_t object=s?s->fence?NUMBER(s->fence):NUMBER(s->queue->timeline):fences[k].word[0];
        const uint64_t want=s?s->fence?0:s->value:fences[k].word[1];
        if(want){semaphore[a]=HANDLE(VkSemaphore,object);value[a++]=want;}else fence[b++]=HANDLE(VkFence,object);
    }
    VkResult r=VK_TIMEOUT;
    if(a) {
        VkSemaphoreWaitInfo w={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,.flags=VK_SEMAPHORE_WAIT_ANY_BIT,
            .semaphoreCount=a,.pSemaphores=semaphore,.pValues=value};
        /* Of two kinds only one can be waited for: the other then waits for this to end. */
        r=v->vk.vkWaitSemaphores(v->logical,&w,b && timeout>200000?200000:timeout);
    } else if(b)r=v->vk.vkWaitForFences(v->logical,b,fence,VK_FALSE,timeout);
    if(r==VK_ERROR_DEVICE_LOST)atomic_store(&v->broken,1);
    return r==VK_SUCCESS || r==VK_ERROR_DEVICE_LOST?AIOS_OK:r==VK_TIMEOUT?AIOS_BUSY:answer(v,r);
}
static void fence_free(void *context,uint32_t i,aios_native fence) {
    if(i>=C->count || fence.word[1]!=OURS)return;      /* what is the application's stays so */
    device *v=&C->devices[i];submission *s=submission_of(fence);queue *q=s->queue;
    (void)pthread_mutex_lock(&q->lock);
    s->next=q->free;q->free=s;q->out--;
    (void)pthread_mutex_unlock(&q->lock);
    atomic_fetch_sub(&v->submissions,1);
}
#undef DEVICE
#undef C

/* --- finding out what there is -------------------------------------------------------------- */
static int has_extension(const VkExtensionProperties *e,uint32_t n,const char *name) {
    for(uint32_t k=0;k<n;k++)if(!strcmp(e[k].extensionName,name))return 1;
    return 0;
}
/* The largest heap that is, or is not, local to the device. */
static int32_t largest(const device *v,int local) {
    int32_t best=-1;
    for(uint32_t h=0;h<v->memory.memoryHeapCount;h++)
        if(((v->memory.memoryHeaps[h].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)!=0)==local &&
           (best<0 || v->memory.memoryHeaps[h].size>v->memory.memoryHeaps[best].size))best=(int32_t)h;
    return best;
}
static void add_domain(device *v,uint32_t kind,uint32_t heap,VkMemoryPropertyFlags need,VkMemoryPropertyFlags like,VkMemoryPropertyFlags avoid) {
    const uint32_t k=v->info.domains;
    const domain d={heap,need,like,avoid};
    if(type_for(v,&d,UINT32_MAX)<0)return;
    v->domain[k]=d;v->info.domains++;
    v->info.domain[k]=(aios_domain_info){.kind=kind,.known=AIOS_KNOWN_TOTAL,.total_bytes=v->memory.memoryHeaps[heap].size,
        .host_access=need&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO};
    v->about.heap[heap].domain=(int32_t)k;
}
static void find_memory(device *v,VkPhysicalDeviceType type) {
    const VkMemoryPropertyFlags local=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
        host=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,cached=VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    v->about.heaps=v->memory.memoryHeapCount;
    for(uint32_t h=0;h<v->memory.memoryHeapCount;h++)
        v->about.heap[h]=(aios_vulkan_heap){v->memory.memoryHeaps[h].size,(v->memory.memoryHeaps[h].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)!=0,-1};
    const int32_t near=largest(v,1),far=largest(v,0);
    /* A heap is a budget of the driver. Several of one device can be one piece of hardware: the
       window through which the host reaches the memory of a graphics card, or the halves that
       some drivers make of the system's memory. So at most two become domains: the memory of
       the device, and that of the system if it is another one. */
    const int shares=type==VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU || type==VK_PHYSICAL_DEVICE_TYPE_CPU;
    if(shares) {
        add_domain(v,AIOS_DOMAIN_UNIFIED,(uint32_t)near,local|host,cached,0);
        if(!v->info.domains)add_domain(v,AIOS_DOMAIN_UNIFIED,(uint32_t)near,local,0,0);
    } else add_domain(v,AIOS_DOMAIN_DEVICE,(uint32_t)near,local,0,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    if(far>=0 && (!shares || v->info.domain[0].host_access!=AIOS_SUPPORT_YES))
        add_domain(v,AIOS_DOMAIN_PINNED,(uint32_t)far,host,cached,0);
    v->info.unified=shares?AIOS_SUPPORT_YES:type==VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU?AIOS_SUPPORT_NO:AIOS_SUPPORT_UNKNOWN;
}
/* 1: usable. */
static int find(aios_vulkan *c,device *v,VkPhysicalDevice physical,uint32_t software) {
    VkPhysicalDeviceIDProperties id={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 p={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,.pNext=&id};
    VkPhysicalDeviceMemoryProperties2 m={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    v->physical=physical;
    c->vk.vkGetPhysicalDeviceProperties2(physical,&p);
    const VkPhysicalDeviceType type=p.properties.deviceType;
    const uint32_t api=p.properties.apiVersion<c->api?p.properties.apiVersion:c->api;
    if(p.properties.apiVersion<VK_API_VERSION_1_1 || (type==VK_PHYSICAL_DEVICE_TYPE_CPU && !software))return 0;
    c->vk.vkGetPhysicalDeviceMemoryProperties2(physical,&m);v->memory=m.memoryProperties;
    aios_device_info *f=&v->info;
    (void)snprintf(f->name,sizeof(f->name),"%.63s",p.properties.deviceName);
    memcpy(f->identity,id.deviceUUID,16);f->known=AIOS_KNOWN_IDENTITY;
    /* Numbers above 16 bits are Khronos' own, for makers of no hardware. */
    if(p.properties.vendorID<=0xffff){f->vendor_id=p.properties.vendorID;f->product_id=p.properties.deviceID;f->known|=AIOS_KNOWN_VENDOR;}
    f->device_class=type==VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU?AIOS_DEVICE_DISCRETE:
        type==VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU?AIOS_DEVICE_INTEGRATED:AIOS_DEVICE_VIRTUAL;
    v->about.api_version=p.properties.apiVersion;v->about.driver_version=p.properties.driverVersion;
    v->about.software=type==VK_PHYSICAL_DEVICE_TYPE_CPU;
    f->peer_transfers=AIOS_SUPPORT_NO;f->cancellation=AIOS_SUPPORT_NO;
    find_memory(v,type);

    uint32_t n=0;VkExtensionProperties *e=NULL;
    if(c->vk.vkEnumerateDeviceExtensionProperties(physical,NULL,&n,NULL)==VK_SUCCESS && n && (e=calloc(n,sizeof(*e)))) {
        if(c->vk.vkEnumerateDeviceExtensionProperties(physical,NULL,&n,e)<VK_SUCCESS)n=0;
        v->about.budget=(uint32_t)has_extension(e,n,VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        v->portability=has_extension(e,n,"VK_KHR_portability_subset");
        if(has_extension(e,n,VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) {
            VkPhysicalDeviceExternalMemoryHostPropertiesEXT h={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
            p.pNext=&h;c->vk.vkGetPhysicalDeviceProperties2(physical,&p);
            v->about.import_alignment=(uint32_t)h.minImportedHostPointerAlignment;
        }
    }
    free(e);
    if(api>=VK_API_VERSION_1_2) {
        VkPhysicalDeviceTimelineSemaphoreFeatures t={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
        VkPhysicalDeviceFeatures2 features={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,.pNext=&t};
        c->vk.vkGetPhysicalDeviceFeatures2(physical,&features);v->about.timeline=t.timelineSemaphore==VK_TRUE;
    }
    f->synchronization=AIOS_SYNC_QUERY|AIOS_SYNC_WAIT|(v->about.timeline?AIOS_SYNC_TIMELINE:0);
    n=0;c->vk.vkGetPhysicalDeviceQueueFamilyProperties(physical,&n,NULL);
    VkQueueFamilyProperties *q=n?calloc(n,sizeof(*q)):NULL;
    if(q)c->vk.vkGetPhysicalDeviceQueueFamilyProperties(physical,&n,q);
    for(uint32_t k=0;q && k<n && f->engines<FAMILIES;k++) {
        const VkQueueFlags flags=q[k].queueFlags;
        /* Computing and drawing include copying, whether the driver says so or not. */
        const uint32_t kinds=(flags&VK_QUEUE_COMPUTE_BIT?AIOS_QUEUE_COMPUTE:0)|
            (flags&(VK_QUEUE_COMPUTE_BIT|VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_TRANSFER_BIT)?AIOS_QUEUE_TRANSFER:0);
        if(!kinds || !q[k].queueCount)continue;
        v->available[f->engines]=q[k].queueCount<QUEUES?q[k].queueCount:QUEUES;
        f->engine[f->engines]=(aios_engine_info){kinds,v->available[f->engines]};
        v->about.family[f->engines++]=k;
    }
    free(q);
    v->about.engines=v->shares=f->engines;memcpy(v->share,v->about.family,sizeof(v->share));
    atomic_store(&v->epoch,1);
    return f->domains && f->engines && pthread_mutex_init(&v->lock,NULL)==0;
}
static int load(aios_vulkan *c,const char *name,char *why,size_t size) {
    void *library=dlopen(name,RTLD_NOW|RTLD_LOCAL|RTLD_NODELETE);
    if(!library)return say(why,size,"%s cannot be loaded: no Vulkan loader is installed",name,0);
    void *f=dlsym(library,"vkGetInstanceProcAddr");PFN_vkGetInstanceProcAddr get;
    if(!f)return say(why,size,"%s is not a Vulkan loader",name,0);
    memcpy(&get,&f,sizeof(f));
    PFN_vkEnumerateInstanceVersion version=(PFN_vkEnumerateInstanceVersion)get(NULL,"vkEnumerateInstanceVersion");
    PFN_vkCreateInstance create=(PFN_vkCreateInstance)get(NULL,"vkCreateInstance");
    uint32_t api=0;
    if(!version || !create || version(&api)!=VK_SUCCESS || api<VK_API_VERSION_1_1)return say(why,size,"the Vulkan loader is older than 1.1%s","",0);
    c->api=api<VK_API_VERSION_1_2?VK_API_VERSION_1_1:VK_API_VERSION_1_2;
    VkApplicationInfo a={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.pEngineName="aios",.apiVersion=c->api};
    VkInstanceCreateInfo i={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&a};
    const VkResult r=create(&i,NULL,&c->instance);
    if(r!=VK_SUCCESS)return say(why,size,r==VK_ERROR_INCOMPATIBLE_DRIVER?"no Vulkan driver is installed%s (%d)":"Vulkan does not start%s: VkResult %d","",(int)r);
    int missing=0;
#define REQUIRED(name) c->vk.name=(PFN_##name)get(c->instance,#name);missing|=!c->vk.name;
    AIOS_VULKAN_INSTANCE(REQUIRED)
#undef REQUIRED
    return missing?say(why,size,"the Vulkan loader lacks a function of 1.1%s","",0):AIOS_OK;
}
int aios_vulkan_create(const aios_vulkan_config *config,aios_vulkan **out,char *why,size_t size) {
    if(out)*out=NULL;
    if(why && size)*why=0;
    if(!out || (config && (config->software>1 || config->reserved)))return AIOS_INVALID;
    aios_vulkan *c=calloc(1,sizeof(*c));if(!c)return AIOS_NOMEM;
    int rc=load(c,config && config->loader?config->loader:"libvulkan.so.1",why,size);
    uint32_t n=0;VkPhysicalDevice *all=NULL;
    if(rc==AIOS_OK && c->vk.vkEnumeratePhysicalDevices(c->instance,&n,NULL)!=VK_SUCCESS)n=0;
    if(n>64)n=64;                          /* as many as an aios_devices has */
    if(rc==AIOS_OK && n && (!(all=calloc(n,sizeof(VkPhysicalDevice))) || !(c->devices=calloc(n,sizeof(*c->devices)))))rc=AIOS_NOMEM;
    if(rc==AIOS_OK && n && c->vk.vkEnumeratePhysicalDevices(c->instance,&n,all)<VK_SUCCESS)n=0;
    for(uint32_t i=0;rc==AIOS_OK && i<n;i++) {
        device *v=&c->devices[c->count];
        if(find(c,v,all[i],config?config->software:0))c->count++;else memset(v,0,sizeof(*v));
    }
    free(all);
    if(rc==AIOS_OK && !c->count)rc=say(why,size,n?"there are only devices that are software or older than Vulkan 1.1%s":"no Vulkan device was found%s","",0);
    if(rc!=AIOS_OK){(void)aios_vulkan_destroy(c);return rc;}
    *out=c;return AIOS_OK;
}
int aios_vulkan_destroy(aios_vulkan *c) {
    if(!c)return AIOS_INVALID;
    for(uint32_t i=0;i<c->count;i++) {
        if(pthread_mutex_lock(&c->devices[i].lock)!=0)return AIOS_INTERNAL;
        const uint32_t busy=c->devices[i].busy;(void)pthread_mutex_unlock(&c->devices[i].lock);
        if(busy)return AIOS_BUSY;
    }
    for(uint32_t i=0;i<c->count;i++){drop_device(&c->devices[i]);(void)pthread_mutex_destroy(&c->devices[i].lock);}
    if(c->instance && c->vk.vkDestroyInstance)c->vk.vkDestroyInstance(c->instance,NULL);
    free(c->devices);free(c);
    return AIOS_OK;
}
int aios_vulkan_backend(aios_vulkan *c,aios_backend *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!c || !out)return AIOS_INVALID;
    /* Not offered: copies between devices, because the memory of one VkDevice means nothing to another. */
    *out=(aios_backend){.size=sizeof(*out),.version=AIOS_BACKEND_VERSION,.name="vulkan",.context=c,.count=count,
        .describe=describe,.sample=sample,.allocate=allocate,.free=release,.queue_create=queue_create,
        .queue_destroy=queue_destroy,.copy=copy,.fence_query=fence_query,.fence_wait=fence_wait,.fence_free=fence_free};
    return AIOS_OK;
}
int aios_vulkan_describe(aios_vulkan *c,uint32_t i,aios_vulkan_device *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!c || i>=c->count || !out)return AIOS_INVALID;
    device *v=&c->devices[i];
    if(pthread_mutex_lock(&v->lock)!=0)return AIOS_INTERNAL;
    *out=v->about;out->active=v->logical!=VK_NULL_HANDLE;
    (void)pthread_mutex_unlock(&v->lock);
    out->broken=atomic_load(&v->broken);out->queues=atomic_load(&v->queues);
    out->allocations=atomic_load(&v->allocations);out->submissions=atomic_load(&v->submissions);
    return AIOS_OK;
}
int aios_vulkan_handles(aios_vulkan *c,uint32_t i,void **instance,void **physical,void **logical) {
    if(instance)*instance=NULL;
    if(physical)*physical=NULL;
    if(logical)*logical=NULL;
    if(!c || i>=c->count)return AIOS_INVALID;
    device *v=&c->devices[i];
    if(logical) {
        const int rc=enter(c,v);if(rc!=AIOS_OK)return rc;
        *logical=v->logical;leave(v,0);
    }
    if(instance)*instance=c->instance;
    if(physical)*physical=v->physical;
    return AIOS_OK;
}
int aios_vulkan_lend_device(aios_vulkan *c,uint32_t i,const aios_vulkan_lent *lent) {
    if(!c || i>=c->count || !lent || !lent->logical || !lent->families || !lent->family_count || lent->family_count>FAMILIES ||
       lent->timeline>1 || lent->import_host>1 || lent->reserved)return AIOS_INVALID;
    device *v=&c->devices[i];device_calls calls;
    const VkDevice d=(VkDevice)lent->logical;
    if(find_device_calls(c,d,&calls)!=AIOS_OK || (lent->timeline && !calls.vkWaitSemaphores) ||
       (lent->import_host && !calls.vkGetMemoryHostPointerPropertiesEXT))return AIOS_REFUSED;
    if(pthread_mutex_lock(&v->lock)!=0)return AIOS_INTERNAL;
    if(v->busy)return pthread_mutex_unlock(&v->lock)==0?AIOS_BUSY:AIOS_INTERNAL;
    drop_device(v);
    v->logical=d;v->vk=calls;v->about.lent=1;v->about.timeline=lent->timeline;
    if(!lent->import_host)v->about.import_alignment=0;
    v->shares=lent->family_count;memcpy(v->share,lent->families,lent->family_count*sizeof(*lent->families));
    if(atomic_exchange(&v->broken,0))atomic_fetch_add(&v->epoch,1);
    return pthread_mutex_unlock(&v->lock)==0?AIOS_OK:AIOS_INTERNAL;
}
int aios_vulkan_wrap_queue(aios_vulkan *c,uint32_t i,const aios_vulkan_queue *own,aios_native *out) {
    if(out)*out=native(0,0);
    if(!c || i>=c->count || !own || !own->queue || own->reserved || !out || !own->lock!=!own->unlock)return AIOS_INVALID;
    device *v=&c->devices[i];queue *q=NULL;
    int rc=enter(c,v);if(rc!=AIOS_OK)return rc;
    rc=begin_queue(v,(VkQueue)own->queue,own->family,&q);
    if(rc==AIOS_OK){q->wrapped=1;q->own=*own;*out=native(number(q),0);atomic_fetch_add(&v->queues,1);}
    leave(v,rc==AIOS_OK);
    return rc;
}
int aios_vulkan_unwrap_queue(aios_vulkan *c,uint32_t i,aios_native which) {
    if(!c || i>=c->count || !which.word[0] || !queue_of(which)->wrapped)return AIOS_INVALID;
    queue *q=queue_of(which);
    if(pthread_mutex_lock(&q->lock)!=0)return AIOS_INTERNAL;
    const uint32_t left=q->out;(void)pthread_mutex_unlock(&q->lock);
    if(left)return AIOS_BUSY;
    queue_destroy(c,i,which);
    return AIOS_OK;
}
int aios_vulkan_submit(aios_vulkan *c,uint32_t i,aios_native which,const void *submits,uint32_t n,aios_native *fence) {
    if(fence)*fence=native(0,0);
    if(!c || i>=c->count || !which.word[0] || (n && !submits) || !fence)return AIOS_INVALID;
    device *v=&c->devices[i];queue *q=queue_of(which);submission *s=NULL;
    static const VkSubmitInfo none;
    if(atomic_load(&v->broken))return AIOS_LOST;
    if(pthread_mutex_lock(&q->lock)!=0)return AIOS_INTERNAL;
    int rc=take_submission(v,q,0,&s);
    if(rc==AIOS_OK)rc=submit(v,q,s,n?submits:&none,n);
    (void)pthread_mutex_unlock(&q->lock);
    if(rc==AIOS_OK)*fence=native(number(s),OURS);
    return rc;
}
aios_native aios_vulkan_fence(uint64_t fence){return native(fence,0);}
aios_native aios_vulkan_timeline(uint64_t semaphore,uint64_t value){return native(semaphore,value);}

/* --- memory that the host has ------------------------------------------------------------------ */
typedef struct {device *device;} import;
static void release_import(void *user,aios_native memory,uint64_t bytes) {
    import *m=user;device *v=m->device;
    (void)bytes;
    end_memory(v,HANDLE(VkBuffer,memory.word[0]),HANDLE(VkDeviceMemory,memory.word[1]));
    atomic_fetch_sub(&v->allocations,1);leave(v,0);free(m);
}
int aios_vulkan_import_host(aios_vulkan *c,uint32_t i,void *host,uint64_t bytes,aios_foreign_memory *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!c || i>=c->count || !host || !bytes || !out)return AIOS_INVALID;
    device *v=&c->devices[i];
    VkBuffer b=VK_NULL_HANDLE;VkDeviceMemory m=VK_NULL_HANDLE;
    int rc=enter(c,v);if(rc!=AIOS_OK)return rc;
    const uint64_t align=v->about.import_alignment;
    if(!align || !v->vk.vkGetMemoryHostPointerPropertiesEXT)rc=AIOS_REFUSED;
    else if((uintptr_t)host%align || bytes%align)rc=AIOS_INVALID;
    import *mine=rc==AIOS_OK?malloc(sizeof(*mine)):NULL;
    if(rc==AIOS_OK && !mine)rc=AIOS_NOMEM;
    const VkExternalMemoryHandleTypeFlagBits kind=VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    if(rc==AIOS_OK) {
        VkExternalMemoryBufferCreateInfo external={.sType=VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,.handleTypes=kind};
        VkBufferCreateInfo info=buffer_info(v,bytes);info.pNext=&external;
        rc=answer(v,v->vk.vkCreateBuffer(v->logical,&info,NULL,&b));
    }
    if(rc==AIOS_OK) {
        VkMemoryHostPointerPropertiesEXT p={.sType=VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
        VkMemoryRequirements r;v->vk.vkGetBufferMemoryRequirements(v->logical,b,&r);
        rc=answer(v,v->vk.vkGetMemoryHostPointerPropertiesEXT(v->logical,kind,host,&p));
        /* Of any heap: the memory is the host's, whichever the driver counts it in. */
        int32_t type=-1;const VkMemoryPropertyFlags need=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for(uint32_t t=0;t<v->memory.memoryTypeCount && type<0;t++)
            if(p.memoryTypeBits&r.memoryTypeBits&1u<<t && (v->memory.memoryTypes[t].propertyFlags&need)==need)type=(int32_t)t;
        if(rc==AIOS_OK && (type<0 || r.size>bytes))rc=AIOS_REFUSED;
        VkImportMemoryHostPointerInfoEXT from={.sType=VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,.handleType=kind,.pHostPointer=host};
        VkMemoryAllocateInfo a={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.pNext=&from,.allocationSize=bytes,.memoryTypeIndex=(uint32_t)type};
        if(rc==AIOS_OK)rc=answer(v,v->vk.vkAllocateMemory(v->logical,&a,NULL,&m));
        if(rc==AIOS_OK)rc=answer(v,v->vk.vkBindBufferMemory(v->logical,b,m,0));
    }
    if(rc!=AIOS_OK){end_memory(v,b,m);free(mine);leave(v,0);return rc;}
    mine->device=v;atomic_fetch_add(&v->allocations,1);
    *out=(aios_foreign_memory){.memory=native(NUMBER(b),NUMBER(m)),.host=host,.release=release_import,.user=mine};
    leave(v,1);
    return AIOS_OK;
}

/* --- by name ------------------------------------------------------------------------ */
static int library_open(const char *options,void **adapter,aios_backend *table,char *why,size_t size) {
    static const char *const keys[]={"loader","software"};
    const char *value[2];char copy[1024];aios_vulkan *c=NULL;
    int rc=aios_backend_options(options,keys,2,value,copy,sizeof(copy),why,size);
    if(rc==AIOS_OK)rc=aios_vulkan_create(&(aios_vulkan_config){.loader=value[0],.software=value[1]!=NULL},&c,why,size);
    if(rc==AIOS_OK)(void)aios_vulkan_backend(c,table);
    *adapter=c;return rc;
}
static int library_close(void *adapter){return aios_vulkan_destroy(adapter);}
AIOS_BACKEND_LIBRARY("vulkan",library_open,library_close)
