/* An imitation of libvulkan.so.1 for tests of the Vulkan adapter: a loader and three made-up
 * devices in one file, as much of them as the adapter and its test use. It is there for
 * what a real driver does not do when asked: fail, lose a device, lack a capability. It is
 * no evidence for any device. */
#define _POSIX_C_SOURCE 200809L
#include "mock_vulkan.h"
#include "vulkan_api.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define EXPORT __attribute__((visibility("default")))
#define GIB (UINT64_C(1)<<30)
/* The loader's own pointer comes first in every handle that is dispatched. */
struct VkInstance_T {void *loader;};
struct VkPhysicalDevice_T {void *loader;int index;};
typedef struct semaphore {VkDevice device;uint64_t value;} semaphore;
typedef struct fence {VkDevice device;int done,pending;} fence;
typedef struct memory {VkDevice device;uint8_t *at;uint64_t bytes;int own;} memory;
typedef struct buffer {VkDevice device;uint64_t bytes;memory *memory;} buffer;
typedef struct {int fill;buffer *from,*to;uint64_t a,b,bytes;uint32_t value;} command;
struct VkCommandBuffer_T {void *loader;struct VkCommandBuffer_T *next;VkDevice device;command c[16];uint32_t n;int state;};   /* 1 recording, 2 ready, 3 pending */
typedef struct pool {VkDevice device;VkCommandBuffer first;} pool;
typedef struct work {struct work *next;uint64_t end;VkCommandBuffer commands;semaphore *signal;uint64_t value;fence *fence;} work;
struct VkQueue_T {void *loader;VkDevice device;work *first,*last;int using;uint32_t family;};
struct VkDevice_T {void *loader;struct VkDevice_T *next;int index,lost,settling,children;int timeline,import;struct VkQueue_T queue[4][8];uint32_t queues[4];};

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static mock_vulkan_plan plan={.devices=3,.version=VK_API_VERSION_1_3};
static mock_vulkan_state state;
static struct VkPhysicalDevice_T cards[3]={{0,0},{0,1},{0,2}};
static VkDevice all;
static void wrong(const char *function,const char *what) {
    if(!state.violations++)(void)snprintf(state.violation,sizeof(state.violation),"%s: %s",function,what);
}
#define WRONG(what) wrong(__func__,what)
#define LOCK (void)pthread_mutex_lock(&lock)
#define UNLOCK (void)pthread_mutex_unlock(&lock)
#define LEAVE(answer) do{VkResult r_=(answer);UNLOCK;return r_;}while(0)
#define MAY_FAIL do{VkResult f_=failing(__func__);if(f_!=VK_SUCCESS)LEAVE(f_);}while(0)
static VkResult failing(const char *name) {
    if(!plan.fail || strcmp(plan.fail,name))return VK_SUCCESS;
    if(plan.after>0){plan.after--;return VK_SUCCESS;}
    if(plan.times<=0)return VK_SUCCESS;
    plan.times--;return (VkResult)plan.result;
}
static uint64_t now(void) {
    struct timespec t;(void)clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec;
}
static void run(const VkCommandBuffer b) {
    for(uint32_t i=0;i<b->n;i++) {
        const command *c=&b->c[i];
        if(!c->to->memory || (!c->fill && !c->from->memory)){wrong("a command","a buffer without memory");continue;}
        uint8_t *to=c->to->memory->at+c->b;
        if(c->fill)for(uint64_t k=0;k+4<=c->bytes;k+=4)memcpy(to+k,&c->value,4);
        else {memmove(to,c->from->memory->at+c->a,c->bytes);state.copies++;}
    }
    b->state=2;
}
/* Does what is due, or, on a lost device, lets go of it without doing it. */
static void advance(VkQueue q,int all_of_it) {
    if(!all_of_it && (plan.hold>>q->device->index&1 || (q->device->lost && q->device->settling)))return;
    const uint64_t t=now();
    while(q->first && (all_of_it || q->first->end<=t)) {
        work *w=q->first;
        if(w->commands){if(q->device->lost)w->commands->state=2;else run(w->commands);}
        if(w->signal && !q->device->lost)w->signal->value=w->value;
        if(w->fence){w->fence->pending=0;w->fence->done=!q->device->lost;}
        q->first=w->next;if(!q->first)q->last=NULL;
        free(w);
    }
}
static void advance_all(VkDevice d) {
    for(int f=0;f<4;f++)for(uint32_t i=0;i<d->queues[f];i++)advance(&d->queue[f][i],0);
}
#define LOST(d) do{if((d)->lost)LEAVE(VK_ERROR_DEVICE_LOST);}while(0)

/* --- the loader and the instance ---------------------------------------------------------- */
static VkResult vkEnumerateInstanceVersion(uint32_t *v){*v=plan.version;return VK_SUCCESS;}
static VkResult vkCreateInstance(const VkInstanceCreateInfo *i,const VkAllocationCallbacks *a,VkInstance *out) {
    (void)a;LOCK;
    if(plan.instance_error)LEAVE((VkResult)plan.instance_error);
    if(!i->pApplicationInfo || i->pApplicationInfo->apiVersion<VK_API_VERSION_1_1)WRONG("asks for 1.0");
    *out=calloc(1,sizeof(**out));state.instances++;LEAVE(*out?VK_SUCCESS:VK_ERROR_OUT_OF_HOST_MEMORY);
}
static void vkDestroyInstance(VkInstance i,const VkAllocationCallbacks *a) {
    (void)a;LOCK;if(all)WRONG("a VkDevice is left");
    state.instances--;UNLOCK;free(i);
}
static VkResult vkEnumeratePhysicalDevices(VkInstance i,uint32_t *n,VkPhysicalDevice *out) {
    (void)i;LOCK;MAY_FAIL;
    if(out){if(*n>(uint32_t)plan.devices)*n=(uint32_t)plan.devices;for(uint32_t k=0;k<*n;k++)out[k]=&cards[k];}
    else *n=(uint32_t)plan.devices;
    LEAVE(VK_SUCCESS);
}
static void vkGetPhysicalDeviceProperties2(VkPhysicalDevice p,VkPhysicalDeviceProperties2 *out) {
    static const struct {const char *name;uint32_t api,vendor,device;VkPhysicalDeviceType type;} is[3]={
        {"Mock graphics card",VK_API_VERSION_1_3,0x10de,0x2c31,VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU},
        {"Mock processor graphics",VK_API_VERSION_1_1,0x8086,0x8a51,VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU},
        {"Mock software",VK_API_VERSION_1_3,0x10005,0,VK_PHYSICAL_DEVICE_TYPE_CPU}};
    VkPhysicalDeviceProperties *q=&out->properties;
    memset(q,0,sizeof(*q));
    (void)snprintf(q->deviceName,sizeof(q->deviceName),"%s",is[p->index].name);
    q->apiVersion=is[p->index].api;q->vendorID=is[p->index].vendor;q->deviceID=is[p->index].device;q->deviceType=is[p->index].type;
    for(VkBaseOutStructure *s=out->pNext;s;s=s->pNext) {
        if(s->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES)
            for(int k=0;k<16;k++)((VkPhysicalDeviceIDProperties*)(void*)s)->deviceUUID[k]=(uint8_t)(0x90+p->index*16+k);
        if(s->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT)
            ((VkPhysicalDeviceExternalMemoryHostPropertiesEXT*)(void*)s)->minImportedHostPointerAlignment=4096;
    }
}
static void vkGetPhysicalDeviceFeatures2(VkPhysicalDevice p,VkPhysicalDeviceFeatures2 *out) {
    for(VkBaseOutStructure *s=out->pNext;s;s=s->pNext)
        if(s->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES)
            ((VkPhysicalDeviceTimelineSemaphoreFeatures*)(void*)s)->timelineSemaphore=p->index!=1;
}
static void vkGetPhysicalDeviceMemoryProperties2(VkPhysicalDevice p,VkPhysicalDeviceMemoryProperties2 *out) {
    enum {L=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,H=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
        K=VK_MEMORY_PROPERTY_HOST_CACHED_BIT};
    VkPhysicalDeviceMemoryProperties *m=&out->memoryProperties;
    memset(m,0,sizeof(*m));
    if(p->index==0) {
        m->memoryHeapCount=3;m->memoryTypeCount=5;
        m->memoryHeaps[0]=(VkMemoryHeap){256*(GIB>>10),VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};     /* the window, first on purpose */
        m->memoryHeaps[1]=(VkMemoryHeap){16*GIB,VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
        m->memoryHeaps[2]=(VkMemoryHeap){32*GIB,0};
        m->memoryTypes[0]=(VkMemoryType){L|H,0};m->memoryTypes[1]=(VkMemoryType){L|H,1};
        m->memoryTypes[2]=(VkMemoryType){L,1};m->memoryTypes[3]=(VkMemoryType){H,2};m->memoryTypes[4]=(VkMemoryType){H|K,2};
    } else {
        m->memoryHeapCount=1;m->memoryTypeCount=2;
        m->memoryHeaps[0]=(VkMemoryHeap){8*GIB,VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
        m->memoryTypes[0]=(VkMemoryType){L,0};m->memoryTypes[1]=(VkMemoryType){L|H|K,0};
    }
    LOCK;
    for(VkBaseOutStructure *s=out->pNext;s;s=s->pNext)if(s->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT)
        for(uint32_t h=0;h<m->memoryHeapCount;h++) {
            ((VkPhysicalDeviceMemoryBudgetPropertiesEXT*)(void*)s)->heapBudget[h]=m->memoryHeaps[h].size/2;
            ((VkPhysicalDeviceMemoryBudgetPropertiesEXT*)(void*)s)->heapUsage[h]=state.bytes;
        }
    UNLOCK;
}
static void vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice p,uint32_t *n,VkQueueFamilyProperties *out) {
    static const VkQueueFamilyProperties is[4]={{.queueFlags=VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT,.queueCount=16},
        {.queueFlags=VK_QUEUE_SPARSE_BINDING_BIT,.queueCount=1},{.queueFlags=VK_QUEUE_COMPUTE_BIT|VK_QUEUE_TRANSFER_BIT,.queueCount=2},
        {.queueFlags=VK_QUEUE_TRANSFER_BIT,.queueCount=1}};
    const uint32_t have=p->index?1:4;
    if(out)for(uint32_t k=0;k<*n && k<have;k++){out[k]=is[k];if(p->index)out[k].queueCount=1;}
    if(!out || *n>have)*n=have;
}
static VkResult vkEnumerateDeviceExtensionProperties(VkPhysicalDevice p,const char *layer,uint32_t *n,VkExtensionProperties *out) {
    static const char *const names[]={VK_EXT_MEMORY_BUDGET_EXTENSION_NAME,VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME,"VK_KHR_portability_subset"};
    const uint32_t have=p->index==0?3:p->index==1?0:2;(void)layer;
    if(out)for(uint32_t k=0;k<*n && k<have;k++){memset(&out[k],0,sizeof(out[k]));(void)snprintf(out[k].extensionName,sizeof(out[k].extensionName),"%s",names[k]);}
    if(!out || *n>have)*n=have;
    return VK_SUCCESS;
}

/* --- devices ---------------------------------------------------------------------------------- */
static VkResult vkCreateDevice(VkPhysicalDevice p,const VkDeviceCreateInfo *i,const VkAllocationCallbacks *a,VkDevice *out) {
    (void)a;LOCK;MAY_FAIL;
    VkDevice d=calloc(1,sizeof(*d));if(!d)LEAVE(VK_ERROR_OUT_OF_HOST_MEMORY);
    d->index=p->index;int portable=p->index!=0;
    for(uint32_t k=0;k<i->queueCreateInfoCount;k++) {
        VkQueueFamilyProperties f[4];uint32_t n=4;vkGetPhysicalDeviceQueueFamilyProperties(p,&n,f);
        const VkDeviceQueueCreateInfo *q=&i->pQueueCreateInfos[k];
        if(q->queueFamilyIndex>=n || !q->queueCount || q->queueCount>f[q->queueFamilyIndex].queueCount || q->queueCount>8){WRONG("queues that are not there");continue;}
        d->queues[q->queueFamilyIndex]=q->queueCount;
        for(uint32_t m=0;m<q->queueCount;m++){d->queue[q->queueFamilyIndex][m].device=d;d->queue[q->queueFamilyIndex][m].family=q->queueFamilyIndex;}
    }
    for(uint32_t k=0;k<i->enabledExtensionCount;k++) {
        if(!strcmp(i->ppEnabledExtensionNames[k],"VK_KHR_portability_subset"))portable=1;
        if(!strcmp(i->ppEnabledExtensionNames[k],VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)){if(p->index==1)WRONG("an extension that is not there");d->import=1;}
    }
    if(!portable)WRONG("VK_KHR_portability_subset has to be enabled");
    for(const VkBaseInStructure *s=i->pNext;s;s=s->pNext)
        if(s->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES){if(p->index==1)WRONG("a feature that is not there");d->timeline=1;}
    d->next=all;all=d;state.devices++;*out=d;LEAVE(VK_SUCCESS);
}
static void vkDestroyDevice(VkDevice d,const VkAllocationCallbacks *a) {
    (void)a;LOCK;
    for(int f=0;f<4;f++)for(uint32_t i=0;i<d->queues[f];i++) {
        advance(&d->queue[f][i],0);
        if(d->queue[f][i].first){WRONG("work is under way");advance(&d->queue[f][i],1);}
    }
    if(d->children)WRONG("something of it is left");
    for(VkDevice *at=&all;*at;at=&(*at)->next)if(*at==d){*at=d->next;break;}
    state.devices--;UNLOCK;free(d);
}
static void vkGetDeviceQueue(VkDevice d,uint32_t family,uint32_t index,VkQueue *out) {
    LOCK;if(family>=4 || index>=d->queues[family]){WRONG("not made with the device");*out=NULL;}else *out=&d->queue[family][index];UNLOCK;
}
static VkResult vkQueueSubmit(VkQueue q,uint32_t n,const VkSubmitInfo *s,VkFence last) {
    LOCK;
    if(q->using)WRONG("two at once on one queue");
    q->using=1;UNLOCK;
    struct timespec t={0,2000};(void)nanosleep(&t,NULL);         /* a chance to get in the way */
    LOCK;q->using=0;MAY_FAIL;LOST(q->device);
    for(uint32_t k=0;k<n || (!n && last && !k);k++) {
        const VkTimelineSemaphoreSubmitInfo *times=n?s[k].pNext:NULL;
        const uint32_t many=n?s[k].commandBufferCount:0;
        for(uint32_t c=0;c<many || (!many && !c);c++) {
            work *w=calloc(1,sizeof(*w));if(!w)LEAVE(VK_ERROR_OUT_OF_HOST_MEMORY);
            const int end=c+1>=many;
            uint64_t begin=now();if(q->last && q->last->end>begin)begin=q->last->end;
            w->end=begin+(many?plan.copy_ns:0);
            if(many) {
                w->commands=s[k].pCommandBuffers[c];
                if(w->commands->state!=2)WRONG("a command buffer that is not ready");
                w->commands->state=3;
            }
            if(end && n && s[k].signalSemaphoreCount) {
                w->signal=(semaphore*)(void*)s[k].pSignalSemaphores[0];
                if(!times || times->signalSemaphoreValueCount!=1){WRONG("a timeline without a value");}else w->value=times->pSignalSemaphoreValues[0];
            }
            if(end && k+1>=n && last){w->fence=(fence*)(void*)last;if(w->fence->done || w->fence->pending)WRONG("the fence is not reset");w->fence->pending=1;}
            if(q->last)q->last->next=w;else q->first=w;
            q->last=w;
        }
    }
    state.submits++;advance(q,0);LEAVE(VK_SUCCESS);
}
static VkResult vkQueueWaitIdle(VkQueue q) {
    LOCK;MAY_FAIL;
    if(q->using)WRONG("somebody submits to it");
    if(q->device->lost){advance(q,1);LEAVE(VK_ERROR_DEVICE_LOST);}
    while(q->first){UNLOCK;struct timespec t={0,20000};(void)nanosleep(&t,NULL);LOCK;advance(q,0);}
    LEAVE(VK_SUCCESS);
}

/* --- memory --------------------------------------------------------------------------------------- */
#define OBJECT(type,handle) ((type*)(void*)(handle))
static VkResult vkCreateBuffer(VkDevice d,const VkBufferCreateInfo *i,const VkAllocationCallbacks *a,VkBuffer *out) {
    (void)a;LOCK;MAY_FAIL;
    buffer *b=calloc(1,sizeof(*b));if(!b)LEAVE(VK_ERROR_OUT_OF_HOST_MEMORY);
    if(i->sharingMode==VK_SHARING_MODE_CONCURRENT && i->queueFamilyIndexCount<2)WRONG("shared by fewer than two");
    b->device=d;b->bytes=i->size;d->children++;state.buffers++;*out=(VkBuffer)(void*)b;LEAVE(VK_SUCCESS);
}
static void vkDestroyBuffer(VkDevice d,VkBuffer h,const VkAllocationCallbacks *a) {
    (void)a;buffer *b=OBJECT(buffer,h);
    LOCK;advance_all(d);
    for(int f=0;f<4;f++)for(uint32_t i=0;i<d->queues[f];i++)for(const work *w=d->queue[f][i].first;w;w=w->next)
        for(uint32_t c=0;w->commands && c<w->commands->n;c++)
            if(w->commands->c[c].from==b || w->commands->c[c].to==b)WRONG("a command still uses it");
    d->children--;state.buffers--;UNLOCK;free(b);
}
static void vkGetBufferMemoryRequirements(VkDevice d,VkBuffer h,VkMemoryRequirements *r) {
    (void)d;*r=(VkMemoryRequirements){.size=(OBJECT(buffer,h)->bytes+255)&~UINT64_C(255),.alignment=256,.memoryTypeBits=UINT32_MAX};
}
static VkResult vkAllocateMemory(VkDevice d,const VkMemoryAllocateInfo *i,const VkAllocationCallbacks *a,VkDeviceMemory *out) {
    (void)a;LOCK;MAY_FAIL;LOST(d);
    memory *m=calloc(1,sizeof(*m));if(!m)LEAVE(VK_ERROR_OUT_OF_HOST_MEMORY);
    m->device=d;m->bytes=i->allocationSize;
    for(const VkBaseInStructure *s=i->pNext;s;s=s->pNext)if(s->sType==VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT) {
        if(!d->import)WRONG("the extension is not enabled");
        m->at=((const VkImportMemoryHostPointerInfoEXT*)(const void*)s)->pHostPointer;
    }
    if(!m->at) {
        void *p=NULL;if(posix_memalign(&p,256,m->bytes)!=0){free(m);LEAVE(VK_ERROR_OUT_OF_DEVICE_MEMORY);}
        m->at=p;m->own=1;state.bytes+=m->bytes;
    }
    d->children++;state.memories++;*out=(VkDeviceMemory)(void*)m;LEAVE(VK_SUCCESS);
}
static void vkFreeMemory(VkDevice d,VkDeviceMemory h,const VkAllocationCallbacks *a) {
    (void)a;memory *m=OBJECT(memory,h);
    LOCK;d->children--;state.memories--;if(m->own)state.bytes-=m->bytes;UNLOCK;
    if(m->own)free(m->at);
    free(m);
}
static VkResult vkBindBufferMemory(VkDevice d,VkBuffer b,VkDeviceMemory m,VkDeviceSize at) {
    (void)d;LOCK;MAY_FAIL;if(at || OBJECT(memory,m)->bytes<OBJECT(buffer,b)->bytes)WRONG("does not fit");
    OBJECT(buffer,b)->memory=OBJECT(memory,m);LEAVE(VK_SUCCESS);
}
static VkResult vkMapMemory(VkDevice d,VkDeviceMemory m,VkDeviceSize at,VkDeviceSize n,VkMemoryMapFlags f,void **out) {
    (void)d;(void)at;(void)n;(void)f;LOCK;MAY_FAIL;*out=OBJECT(memory,m)->at;LEAVE(VK_SUCCESS);
}
static VkResult vkGetMemoryHostPointerPropertiesEXT(VkDevice d,VkExternalMemoryHandleTypeFlagBits t,const void *p,VkMemoryHostPointerPropertiesEXT *out) {
    (void)t;(void)p;LOCK;if(!d->import)WRONG("the extension is not enabled");
    MAY_FAIL;out->memoryTypeBits=UINT32_MAX;LEAVE(VK_SUCCESS);
}

/* --- commands ----------------------------------------------------------------------------------------- */
static VkResult vkCreateCommandPool(VkDevice d,const VkCommandPoolCreateInfo *i,const VkAllocationCallbacks *a,VkCommandPool *out) {
    (void)a;(void)i;LOCK;MAY_FAIL;
    pool *p=calloc(1,sizeof(*p));if(!p)LEAVE(VK_ERROR_OUT_OF_HOST_MEMORY);
    p->device=d;d->children++;state.pools++;*out=(VkCommandPool)(void*)p;LEAVE(VK_SUCCESS);
}
static void vkDestroyCommandPool(VkDevice d,VkCommandPool h,const VkAllocationCallbacks *a) {
    (void)a;pool *p=OBJECT(pool,h);
    LOCK;advance_all(d);
    for(VkCommandBuffer b=p->first,next;b;b=next){next=b->next;if(b->state==3)WRONG("a command buffer of it is under way");free(b);}
    d->children--;state.pools--;UNLOCK;free(p);
}
static VkResult vkAllocateCommandBuffers(VkDevice d,const VkCommandBufferAllocateInfo *i,VkCommandBuffer *out) {
    LOCK;MAY_FAIL;pool *p=OBJECT(pool,i->commandPool);
    for(uint32_t k=0;k<i->commandBufferCount;k++) {
        VkCommandBuffer b=calloc(1,sizeof(*b));if(!b)LEAVE(VK_ERROR_OUT_OF_HOST_MEMORY);
        b->device=d;b->next=p->first;p->first=b;out[k]=b;
    }
    LEAVE(VK_SUCCESS);
}
static VkResult vkBeginCommandBuffer(VkCommandBuffer b,const VkCommandBufferBeginInfo *i) {
    (void)i;LOCK;MAY_FAIL;if(b->state==3)WRONG("it is under way");
    b->n=0;b->state=1;LEAVE(VK_SUCCESS);
}
static VkResult vkEndCommandBuffer(VkCommandBuffer b){LOCK;MAY_FAIL;if(b->state!=1)WRONG("not begun");b->state=2;LEAVE(VK_SUCCESS);}
static void vkCmdPipelineBarrier(VkCommandBuffer b,VkPipelineStageFlags x,VkPipelineStageFlags y,VkDependencyFlags f,uint32_t n,
    const VkMemoryBarrier *m,uint32_t bn,const VkBufferMemoryBarrier *bm,uint32_t in,const VkImageMemoryBarrier *im) {
    (void)x;(void)y;(void)f;(void)n;(void)m;(void)bn;(void)bm;(void)in;(void)im;
    LOCK;if(b->state!=1)WRONG("not recording");UNLOCK;
}
static void add(const char *function,VkCommandBuffer b,command c) {
    LOCK;
    if(b->state!=1 || b->n==16)wrong(function,"not recording, or too much");else b->c[b->n++]=c;
    if(c.b+c.bytes>c.to->bytes || (c.from && c.a+c.bytes>c.from->bytes))wrong(function,"beyond the buffer");
    UNLOCK;
}
static void vkCmdCopyBuffer(VkCommandBuffer b,VkBuffer from,VkBuffer to,uint32_t n,const VkBufferCopy *r) {
    for(uint32_t k=0;k<n;k++)add(__func__,b,(command){0,OBJECT(buffer,from),OBJECT(buffer,to),r[k].srcOffset,r[k].dstOffset,r[k].size,0});
}
static void vkCmdFillBuffer(VkCommandBuffer b,VkBuffer to,VkDeviceSize at,VkDeviceSize n,uint32_t value) {
    add(__func__,b,(command){1,NULL,OBJECT(buffer,to),0,at,n,value});
}

/* --- ends -------------------------------------------------------------------------------------------------- */
static VkResult vkCreateFence(VkDevice d,const VkFenceCreateInfo *i,const VkAllocationCallbacks *a,VkFence *out) {
    (void)a;(void)i;LOCK;MAY_FAIL;fence *f=calloc(1,sizeof(*f));if(!f)LEAVE(VK_ERROR_OUT_OF_HOST_MEMORY);
    f->device=d;d->children++;state.fences++;*out=(VkFence)(void*)f;LEAVE(VK_SUCCESS);
}
static void vkDestroyFence(VkDevice d,VkFence h,const VkAllocationCallbacks *a) {
    (void)a;LOCK;advance_all(d);if(OBJECT(fence,h)->pending)WRONG("it is waited for");d->children--;state.fences--;UNLOCK;free(OBJECT(fence,h));
}
static VkResult vkResetFences(VkDevice d,uint32_t n,const VkFence *h) {
    LOCK;MAY_FAIL;advance_all(d);
    for(uint32_t k=0;k<n;k++){if(OBJECT(fence,h[k])->pending)WRONG("it is waited for");OBJECT(fence,h[k])->done=0;}
    LEAVE(VK_SUCCESS);
}
static VkResult status(VkDevice d,VkFence h) {
    advance_all(d);
    if(OBJECT(fence,h)->done)return VK_SUCCESS;
    return d->lost && !d->settling?VK_ERROR_DEVICE_LOST:VK_NOT_READY;
}
static VkResult vkGetFenceStatus(VkDevice d,VkFence h){LOCK;MAY_FAIL;LEAVE(status(d,h));}
static VkResult vkWaitForFences(VkDevice d,uint32_t n,const VkFence *h,VkBool32 every,uint64_t ns) {
    const uint64_t until=now()+ns;
    for(;;) {
        LOCK;MAY_FAIL;
        for(uint32_t k=0;k<n && !every;k++){VkResult r=status(d,h[k]);if(r!=VK_NOT_READY)LEAVE(r);}
        UNLOCK;
        if(now()>=until)return VK_TIMEOUT;
        struct timespec t={0,20000};(void)nanosleep(&t,NULL);
    }
}
static VkResult vkCreateSemaphore(VkDevice d,const VkSemaphoreCreateInfo *i,const VkAllocationCallbacks *a,VkSemaphore *out) {
    (void)a;LOCK;MAY_FAIL;
    const VkSemaphoreTypeCreateInfo *t=i->pNext;
    if(!t || t->semaphoreType!=VK_SEMAPHORE_TYPE_TIMELINE || !d->timeline)WRONG("only timelines, and where they are enabled");
    semaphore *s=calloc(1,sizeof(*s));if(!s)LEAVE(VK_ERROR_OUT_OF_HOST_MEMORY);
    s->device=d;d->children++;state.semaphores++;*out=(VkSemaphore)(void*)s;LEAVE(VK_SUCCESS);
}
static void vkDestroySemaphore(VkDevice d,VkSemaphore h,const VkAllocationCallbacks *a) {
    (void)a;LOCK;advance_all(d);
    for(int f=0;f<4;f++)for(uint32_t i=0;i<d->queues[f];i++)for(const work *w=d->queue[f][i].first;w;w=w->next)
        if(w->signal==OBJECT(semaphore,h))WRONG("it is still to be signalled");
    d->children--;state.semaphores--;UNLOCK;free(OBJECT(semaphore,h));
}
static VkResult vkGetSemaphoreCounterValue(VkDevice d,VkSemaphore h,uint64_t *out) {
    LOCK;MAY_FAIL;advance_all(d);if(d->lost && !d->settling)LEAVE(VK_ERROR_DEVICE_LOST);
    *out=OBJECT(semaphore,h)->value;LEAVE(VK_SUCCESS);
}
static VkResult vkWaitSemaphores(VkDevice d,const VkSemaphoreWaitInfo *i,uint64_t ns) {
    const uint64_t until=now()+ns;
    for(;;) {
        LOCK;MAY_FAIL;advance_all(d);
        for(uint32_t k=0;k<i->semaphoreCount;k++)if(OBJECT(semaphore,i->pSemaphores[k])->value>=i->pValues[k])LEAVE(VK_SUCCESS);
        if(d->lost && !d->settling)LEAVE(VK_ERROR_DEVICE_LOST);
        UNLOCK;
        if(now()>=until)return VK_TIMEOUT;
        struct timespec t={0,20000};(void)nanosleep(&t,NULL);
    }
}

/* --- names ------------------------------------------------------------------------------------------------------- */
static PFN_vkVoidFunction vkGetDeviceProcAddr(VkDevice d,const char *name) {
#define NAME(f) if(!strcmp(name,#f))return (PFN_vkVoidFunction)f;
    if(d && !d->timeline && (!strcmp(name,"vkWaitSemaphores") || !strcmp(name,"vkGetSemaphoreCounterValue")))return NULL;
    if(d && !d->import && !strcmp(name,"vkGetMemoryHostPointerPropertiesEXT"))return NULL;
    AIOS_VULKAN_DEVICE(NAME,NAME) NAME(vkCmdFillBuffer)
    return NULL;
}
EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance i,const char *name) {
    (void)i;
    if(!strcmp(name,"vkEnumerateInstanceVersion"))return plan.version?(PFN_vkVoidFunction)vkEnumerateInstanceVersion:NULL;
    NAME(vkCreateInstance) AIOS_VULKAN_INSTANCE(NAME)
    return vkGetDeviceProcAddr(NULL,name);
}
static void set_plan(const mock_vulkan_plan *p){LOCK;plan=*p;UNLOCK;}
static void get_state(mock_vulkan_state *s){LOCK;*s=state;UNLOCK;}
static void lose(int index,int later) {
    LOCK;
    for(VkDevice d=all;d;d=d->next)if(d->index==index) {
        d->lost=1;d->settling=later;
        if(!later)for(int f=0;f<4;f++)for(uint32_t i=0;i<d->queues[f];i++)advance(&d->queue[f][i],1);
    }
    UNLOCK;
}
EXPORT const mock_vulkan_calls *mock_vulkan_control(void) {
    static const mock_vulkan_calls calls={set_plan,get_state,lose};
    return &calls;
}
