/* The Vulkan adapter under the runtime that uses it.
 *   test_vulkan            with an imitation of a loader (tests/mocks/mock_vulkan.c): failures, loss, missing
 *                          capabilities. No evidence for any driver.
 *   test_vulkan software   with the loader of this machine and a device that is software, such as Mesa's
 *                          lavapipe: a real driver, no graphics hardware. Leaves with 77 if there is none.
 *   test_vulkan hardware   the same with the first device that is hardware. */
#define _POSIX_C_SOURCE 200809L
#include "support/aios_test.h"
#include "support/device_rig.h"
#include "aios/backends/vulkan.h"
#include "mock_vulkan.h"
#include "vulkan_api.h"
#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define GIB (UINT64_C(1)<<30)
static const mock_vulkan_calls *mock;                  /* NULL: a real one */
static aios_vulkan_config which={.software=1};
static PFN_vkGetInstanceProcAddr get;
static mock_vulkan_plan plan;
static void set(void){if(mock)mock->plan(&plan);}
static void fresh(void){plan=(mock_vulkan_plan){.devices=3,.version=VK_API_VERSION_1_3};set();}
static mock_vulkan_state look(void) {
    mock_vulkan_state s;memset(&s,0,sizeof(s));
    if(mock)mock->state(&s);
    if(s.violations)(void)fprintf(stderr,"violation: %s\n",s.violation);
    MUST(!s.violations);
    return s;
}
static void nothing_left(void) {
    mock_vulkan_state s=look();
    CHECK(!s.instances && !s.devices && !s.buffers && !s.memories && !s.pools && !s.semaphores && !s.fences && !s.bytes);
}

/* --- a runtime with the adapter ------------------------------------------------------------- */
typedef struct {devices_rig r;aios_vulkan *c;aios_backend b;uint32_t n;aios_device device[8];
    aios_domain memory[8],pinned[8];aios_queue queue[8];} bench;
static void measure(bench *t){if(!atomic_load(&rig_live_clock))rig_pass(1);MUST(aios_devices_observe(t->r.d)==AIOS_OK);}
static void find_devices(bench *t) {
    aios_device all[9];uint32_t many=0;
    CHECK(aios_devices_list(t->r.d,all,9,&many)==AIOS_OK && many>=t->n+1);
    for(uint32_t i=0;i<t->n;i++) {
        t->device[i]=all[many-t->n+i];
        CHECK(aios_device_domain(t->r.d,t->device[i],0,&t->memory[i])==AIOS_OK);
        (void)aios_device_domain(t->r.d,t->device[i],1,&t->pinned[i]);
    }
}
static void open_bench(bench *t,int threads) {
    memset(t,0,sizeof(*t));
    devices_rig_config n={.base={.lanes=2,.contexts=4,.pool={.queue_capacity=64,.deferrable_capacity=16}},.threads=threads};
    n.base.memory=(aios_memory_config){MIB,64,0};n.base.private_bytes=65536;
    rig_devices_open(&t->r,&n);
    char why[160];
    int rc=aios_vulkan_create(&which,&t->c,why,sizeof(why));
    if(rc!=AIOS_OK)(void)fprintf(stderr,"%s\n",why);
    CHECK(rc==AIOS_OK && !*why && aios_vulkan_backend(t->c,&t->b)==AIOS_OK);
    aios_device_limits l=RIG_LIMITS;l.max_sample_age_ns=UINT64_C(4000000000);l.memory_bytes=64*MIB;l.unmeasured=1;
    CHECK(aios_devices_attach(t->r.d,&t->b,&l,&t->n)==AIOS_OK && t->n);
    find_devices(t);measure(t);
    CHECK(!look().devices);                                                        /* looking makes no VkDevice */
}
static int make_queue(bench *t,uint32_t i) {
    aios_queue_spec q={t->device[i],0,16,AIOS_QUEUE_ORDERED,0};
    return aios_queue_create(t->r.d,&q,&t->queue[i]);
}
static void close_bench(bench *t) {
    for(uint32_t i=0;i<t->n;i++)if(t->queue[i].generation)CHECK(aios_queue_destroy(t->r.d,t->queue[i])==AIOS_OK);
    CHECK(aios_devices_detach(t->r.d,"vulkan")==AIOS_OK && aios_vulkan_destroy(t->c)==AIOS_OK);
    rig_devices_shut(&t->r);
    nothing_left();
}
static aios_vulkan_device about(bench *t,uint32_t i){aios_vulkan_device d;MUST(aios_vulkan_describe(t->c,i,&d)==AIOS_OK);return d;}
static aios_device_status status(bench *t,uint32_t i){aios_device_status s;MUST(aios_device_get_status(t->r.d,t->device[i],&s)==AIOS_OK);return s;}
static aios_device_info info(bench *t,uint32_t i){aios_device_info f;MUST(aios_device_describe(t->r.d,t->device[i],&f)==AIOS_OK);return f;}
static aios_allocation take(bench *t,aios_domain where,uint64_t bytes) {
    aios_allocation a;aios_allocation_spec s={.domain=where,.bytes=bytes,.purpose=AIOS_ALLOCATION_PRIVATE};
    MUST(aios_allocation_create(t->r.d,&s,&a)==AIOS_OK);return a;
}
typedef struct {atomic_int n;aios_operation_result last;} ends;
static void ended(void *user,const aios_operation_result *o){ends *e=user;e->last=*o;atomic_fetch_add(&e->n,1);}
static aios_transfer_end at(aios_allocation a,uint64_t offset){return (aios_transfer_end){.allocation=a,.offset=offset};}
static int copy_on(bench *t,aios_queue q,aios_transfer_direction way,const aios_transfer *what,uint32_t n,ends *e) {
    aios_operation o;aios_operation_spec s={.queue=q,.done=ended,.user=e};
    return aios_operation_transfer(t->r.d,&s,way,what,n,&o);
}
static int copy(bench *t,uint32_t i,aios_transfer_direction way,const aios_transfer *what,uint32_t n,ends *e){return copy_on(t,t->queue[i],way,what,n,e);}
static void wait_for(bench *t,ends *e,int n){AWAIT(((void)(atomic_load(&rig_live_clock)?0:rig_step(&t->r)),atomic_load(&e->n)>=n));CHECK(atomic_load(&e->n)==n);}
/* Memory that both see, wherever the device keeps it. */
static aios_domain seen(bench *t,uint32_t i){return info(t,i).domain[0].host_access==AIOS_SUPPORT_YES?t->memory[i]:t->pinned[i];}
static uint8_t *bytes_of(bench *t,aios_allocation a){void *p;MUST(aios_allocation_host(t->r.d,a,&p)==AIOS_OK && p);return p;}

/* --- the application's side: its own calls of Vulkan ------------------------------------------- */
typedef struct {VkDevice d;PFN_vkCreateCommandPool pool;PFN_vkDestroyCommandPool end_pool;PFN_vkAllocateCommandBuffers buffers;
    PFN_vkBeginCommandBuffer begin;PFN_vkEndCommandBuffer end;PFN_vkCmdFillBuffer fill;PFN_vkCmdPipelineBarrier barrier;
    PFN_vkGetDeviceQueue queue;PFN_vkQueueSubmit submit;PFN_vkDestroyDevice end_device;PFN_vkCreateFence fence;PFN_vkDestroyFence end_fence;} own_calls;
static own_calls calls_for(VkInstance i,VkDevice d) {
    PFN_vkGetDeviceProcAddr f=(PFN_vkGetDeviceProcAddr)get(i,"vkGetDeviceProcAddr");
#define OF(name) (PFN_##name)f(d,#name)
    own_calls c={d,OF(vkCreateCommandPool),OF(vkDestroyCommandPool),OF(vkAllocateCommandBuffers),OF(vkBeginCommandBuffer),OF(vkEndCommandBuffer),
        OF(vkCmdFillBuffer),OF(vkCmdPipelineBarrier),OF(vkGetDeviceQueue),OF(vkQueueSubmit),OF(vkDestroyDevice),OF(vkCreateFence),OF(vkDestroyFence)};
    MUST(c.pool && c.fill && c.submit && c.end_device && c.fence);
    return c;
}
/* Commands of its own: sets a buffer to a value. */
static VkCommandBuffer fill(const own_calls *c,uint32_t family,VkCommandPool *pool,uint64_t buffer,uint32_t value) {
    VkCommandBuffer b;
    if(!*pool) {
        VkCommandPoolCreateInfo p={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family};
        MUST(c->pool(c->d,&p,NULL,pool)==VK_SUCCESS);
    }
    VkCommandBufferAllocateInfo a={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=*pool,.commandBufferCount=1};
    VkCommandBufferBeginInfo i={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    MUST(c->buffers(c->d,&a,&b)==VK_SUCCESS && c->begin(b,&i)==VK_SUCCESS);
    c->fill(b,(VkBuffer)(uintptr_t)buffer,0,4096,value);
    VkMemoryBarrier m={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.dstAccessMask=VK_ACCESS_HOST_READ_BIT|VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT};
    c->barrier(b,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT|VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&m,0,NULL,0,NULL);
    MUST(c->end(b)==VK_SUCCESS);
    return b;
}
static int all_are(const uint8_t *p,size_t n,uint8_t value){for(size_t i=0;i<n;i++)if(p[i]!=value)return 0;return 1;}

/* --- with every kind of device --------------------------------------------------------------------- */
static void test_copies(bench *t,uint32_t i) {
    const aios_domain ram=seen(t,i);
    const int apart=info(t,i).domain[0].host_access!=AIOS_SUPPORT_YES;
    ends e={0};
    CHECK(make_queue(t,i)==AIOS_OK && about(t,i).active && about(t,i).queues==1);
    aios_allocation in=take(t,ram,65536),mid=take(t,t->memory[i],65536),two=take(t,t->memory[i],65536),out=take(t,ram,65536);
    uint8_t *a=bytes_of(t,in),*z=bytes_of(t,out);
    for(size_t k=0;k<65536;k++)a[k]=(uint8_t)(k*11+(k>>8));
    memset(z,0,65536);
    aios_transfer up[2]={{at(in,32768),at(mid,32768),32768},{at(in,0),at(mid,0),32768}},over={at(mid,0),at(two,0),65536},down={at(two,0),at(out,0),65536};
    CHECK(copy(t,i,apart?AIOS_TRANSFER_TO_DEVICE:AIOS_TRANSFER_WITHIN,up,2,&e)==AIOS_OK);
    /* One after the other without waiting: the queue is ordered, and the copies see each other. */
    CHECK(copy(t,i,AIOS_TRANSFER_WITHIN,&over,1,&e)==AIOS_OK);
    CHECK(copy(t,i,apart?AIOS_TRANSFER_FROM_DEVICE:AIOS_TRANSFER_WITHIN,&down,1,&e)==AIOS_OK);
    wait_for(t,&e,3);
    CHECK(e.last.outcome==AIOS_TASK_COMPLETED && !memcmp(a,z,65536) && !about(t,i).submissions);
    /* An address of the host's is no memory of Vulkan, and is not made one in secret. */
    aios_transfer plain={{.address=a},at(mid,0),4096};
    CHECK(copy(t,i,AIOS_TRANSFER_TO_DEVICE,&plain,1,&e)==AIOS_REFUSED && atomic_load(&e.n)==3);
    /* Onto itself is refused before anybody is asked. */
    aios_transfer self={at(mid,0),at(mid,4096),8192};
    CHECK(copy(t,i,AIOS_TRANSFER_WITHIN,&self,1,&e)==AIOS_INVALID);
    self.bytes=4096;CHECK(copy(t,i,AIOS_TRANSFER_WITHIN,&self,1,&e)==AIOS_OK);
    wait_for(t,&e,4);
    rig_release(&t->r,in,NULL);rig_release(&t->r,mid,NULL);rig_release(&t->r,two,NULL);rig_release(&t->r,out,NULL);
}
/* Work of the application's own on a queue of the runtime's. */
static void test_own_work(bench *t,uint32_t i) {
    void *instance,*physical,*logical;
    CHECK(aios_vulkan_handles(t->c,i,&instance,&physical,&logical)==AIOS_OK && instance && physical && logical);
    own_calls c=calls_for(instance,logical);
    aios_allocation a=take(t,seen(t,i),4096);uint8_t *p=bytes_of(t,a);
    aios_native n,f;aios_queue_info q;VkCommandPool pool=VK_NULL_HANDLE;ends e={0};aios_operation id;
    CHECK(aios_allocation_native(t->r.d,a,&n)==AIOS_OK && aios_queue_describe(t->r.d,t->queue[i],&q)==AIOS_OK);
    VkCommandBuffer b[2]={fill(&c,about(t,i).family[0],&pool,n.word[0],0x11111111),fill(&c,about(t,i).family[0],&pool,n.word[0],0x22222222)};
    aios_allocation_use use={a,AIOS_ACCESS_WRITE,0};
    for(int k=0;k<2;k++) {
        aios_operation_spec s={.queue=t->queue[i],.kind=AIOS_OPERATION_COMPUTE,.uses=&use,.use_count=1,.done=ended,.user=&e};
        VkSubmitInfo w={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&b[k]};
        CHECK(aios_operation_begin(t->r.d,&s,&id)==AIOS_OK && aios_vulkan_submit(t->c,i,q.native,&w,1,&f)==AIOS_OK);
        CHECK(aios_operation_submitted(t->r.d,id,&f,1)==AIOS_OK);
        wait_for(t,&e,k+1);
        CHECK(e.last.outcome==AIOS_TASK_COMPLETED && all_are(p,4096,k?0x22:0x11));
    }
    /* Nothing but the mark. */
    aios_operation_spec s={.queue=t->queue[i],.kind=AIOS_OPERATION_COMPUTE,.done=ended,.user=&e};
    CHECK(aios_operation_begin(t->r.d,&s,&id)==AIOS_OK && aios_vulkan_submit(t->c,i,q.native,NULL,0,&f)==AIOS_OK);
    CHECK(aios_operation_submitted(t->r.d,id,&f,1)==AIOS_OK);wait_for(t,&e,3);
    c.end_pool(c.d,pool,NULL);
    rig_release(&t->r,a,NULL);
}
/* Memory that the host has already, without a copy. */
static void test_import(bench *t,uint32_t i) {
    const uint32_t align=about(t,i).import_alignment;
    void *raw=NULL;aios_foreign_memory m;
    MUST(posix_memalign(&raw,65536,131072)==0);
    if(!align)CHECK(aios_vulkan_import_host(t->c,i,raw,65536,&m)==AIOS_REFUSED);
    else {
        CHECK(aios_vulkan_import_host(t->c,i,(uint8_t*)raw+1,65536,&m)==AIOS_INVALID && aios_vulkan_import_host(t->c,i,raw,65537,&m)==AIOS_INVALID);
        const uint32_t before=about(t,i).allocations;
        CHECK(aios_vulkan_import_host(t->c,i,raw,65536,&m)==AIOS_OK && m.host==raw && about(t,i).allocations==before+1);
        aios_allocation_spec s={.domain=seen(t,i),.bytes=65536,.purpose=AIOS_ALLOCATION_PRIVATE};aios_allocation a,z=take(t,seen(t,i),65536);
        CHECK(aios_allocation_adopt(t->r.d,&s,&m,&a)==AIOS_OK);
        aios_domain_status d;CHECK(aios_domain_get_status(t->r.d,seen(t,i),&d)==AIOS_OK && d.registered_bytes==65536 && d.committed_bytes==65536);
        memset(raw,0x5c,65536);memset(bytes_of(t,z),0,65536);
        ends e={0};
        if(info(t,i).domain[0].host_access==AIOS_SUPPORT_YES) {
            aios_transfer c={at(a,0),at(z,0),65536};
            CHECK(copy(t,i,AIOS_TRANSFER_WITHIN,&c,1,&e)==AIOS_OK);wait_for(t,&e,1);
        } else {
            aios_allocation mid=take(t,t->memory[i],65536);
            aios_transfer up={at(a,0),at(mid,0),65536},down={at(mid,0),at(z,0),65536};
            CHECK(copy(t,i,AIOS_TRANSFER_TO_DEVICE,&up,1,&e)==AIOS_OK && copy(t,i,AIOS_TRANSFER_FROM_DEVICE,&down,1,&e)==AIOS_OK);
            wait_for(t,&e,2);rig_release(&t->r,mid,NULL);
        }
        CHECK(all_are(bytes_of(t,z),65536,0x5c));
        rig_release(&t->r,a,NULL);rig_release(&t->r,z,NULL);
        CHECK(about(t,i).allocations==before && all_are(raw,65536,0x5c));           /* the caller's, as before */
    }
    free(raw);
}
/* An application with a VkDevice, a queue and a fence of its own. */
static pthread_mutex_t own_mutex=PTHREAD_MUTEX_INITIALIZER;static int locked;
static void lock_own(void *user){(void)pthread_mutex_lock(&own_mutex);(*(int*)user)++;}
static void unlock_own(void *user){(void)user;(void)pthread_mutex_unlock(&own_mutex);}
static void test_lent(bench *t,uint32_t i) {
    void *instance,*physical;
    CHECK(aios_vulkan_handles(t->c,i,&instance,&physical,NULL)==AIOS_OK);
    const uint32_t family=about(t,i).family[0],timeline=about(t,i).timeline;
    PFN_vkCreateDevice create=(PFN_vkCreateDevice)get(instance,"vkCreateDevice");
    const float one=1;const char *portable="VK_KHR_portability_subset";
    VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=family,.queueCount=1,.pQueuePriorities=&one};
    VkPhysicalDeviceTimelineSemaphoreFeatures tf={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,.timelineSemaphore=VK_TRUE};
    VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.pNext=timeline?&tf:NULL,.queueCreateInfoCount=1,.pQueueCreateInfos=&qi,
        .enabledExtensionCount=mock && !i,.ppEnabledExtensionNames=&portable};
    VkDevice mine;VkQueue queue;
    CHECK(create((VkPhysicalDevice)physical,&di,NULL,&mine)==VK_SUCCESS);
    own_calls c=calls_for(instance,mine);c.queue(mine,family,0,&queue);
    aios_vulkan_lent lent={.logical=mine,.families=&family,.family_count=1,.timeline=timeline};
    if(t->queue[i].generation) {
        CHECK(aios_vulkan_lend_device(t->c,i,&lent)==AIOS_BUSY);
        CHECK(aios_queue_destroy(t->r.d,t->queue[i])==AIOS_OK);t->queue[i].generation=0;
    }
    CHECK(aios_vulkan_lend_device(t->c,i,&lent)==AIOS_OK && about(t,i).lent && !about(t,i).import_alignment);
    CHECK(make_queue(t,i)==AIOS_REFUSED);                                         /* its queues are the application's to give */
    aios_vulkan_queue w={.queue=queue,.family=family,.lock=lock_own,.unlock=unlock_own,.user=&locked};aios_native n;aios_queue q;
    locked=0;
    CHECK(aios_vulkan_wrap_queue(t->c,i,&w,&n)==AIOS_OK);
    aios_queue_spec qs={t->device[i],0,4,AIOS_QUEUE_ORDERED,0};
    CHECK(aios_queue_adopt(t->r.d,&qs,n,&q)==AIOS_OK);
    aios_allocation a=take(t,seen(t,i),4096),b=take(t,seen(t,i),4096);aios_native m;ends e={0};
    CHECK(aios_allocation_native(t->r.d,a,&m)==AIOS_OK);
    /* Its own submission with its own fence, which stays its own. */
    VkCommandPool pool=VK_NULL_HANDLE;VkCommandBuffer cb=fill(&c,family,&pool,m.word[0],0x33333333);
    VkFenceCreateInfo fi={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};VkFence fence;
    CHECK(c.fence(mine,&fi,NULL,&fence)==VK_SUCCESS);
    aios_operation id;aios_operation_spec s={.queue=q,.kind=AIOS_OPERATION_COMPUTE,.done=ended,.user=&e};
    VkSubmitInfo si={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cb};
    CHECK(aios_operation_begin(t->r.d,&s,&id)==AIOS_OK);
    (void)pthread_mutex_lock(&own_mutex);CHECK(c.submit(queue,1,&si,fence)==VK_SUCCESS);(void)pthread_mutex_unlock(&own_mutex);
    aios_native f=aios_vulkan_fence((uint64_t)(uintptr_t)fence);
    CHECK(aios_operation_submitted(t->r.d,id,&f,0)==AIOS_OK);wait_for(t,&e,1);
    CHECK(all_are(bytes_of(t,a),4096,0x33) && locked==0);
    if(info(t,i).domain[0].host_access==AIOS_SUPPORT_YES) {
        aios_transfer x={at(a,0),at(b,0),4096};
        CHECK(copy_on(t,q,AIOS_TRANSFER_WITHIN,&x,1,&e)==AIOS_OK);wait_for(t,&e,2);
        CHECK(all_are(bytes_of(t,b),4096,0x33) && locked==1);                       /* with its lock */
    }
    rig_release(&t->r,a,NULL);rig_release(&t->r,b,NULL);
    CHECK(aios_queue_destroy(t->r.d,q)==AIOS_OK && aios_vulkan_unwrap_queue(t->c,i,n)==AIOS_OK && !about(t,i).queues);
    c.end_fence(mine,fence,NULL);c.end_pool(mine,pool,NULL);
    /* The adapter lets go of it without destroying it. */
    CHECK(aios_devices_detach(t->r.d,"vulkan")==AIOS_OK);
    CHECK(!mock || look().devices==1);
    c.end_device(mine,NULL);CHECK(aios_vulkan_destroy(t->c)==AIOS_OK);              /* a child of its instance */
    rig_devices_shut(&t->r);nothing_left();
}
typedef struct {bench *t;uint32_t i,which;int failed;} worker_;
static void *work(void *p) {
    worker_ *w=p;bench *t=w->t;const aios_domain ram=seen(t,w->i);
    const int apart=info(t,w->i).domain[0].host_access!=AIOS_SUPPORT_YES;
    for(uint32_t round=0;round<30 && !w->failed;round++) {
        ends e={0};aios_allocation in=take(t,ram,4096),mid=take(t,t->memory[w->i],4096),out=take(t,ram,4096);
        memset(bytes_of(t,in),(int)(w->which*30+round),4096);
        aios_transfer up={at(in,0),at(mid,0),4096},down={at(mid,0),at(out,0),4096};
        int rc;
        while((rc=copy(t,w->i,apart?AIOS_TRANSFER_TO_DEVICE:AIOS_TRANSFER_WITHIN,&up,1,&e))==AIOS_BUSY)rig_nap();
        if(rc!=AIOS_OK){w->failed=1;break;}
        while((rc=copy(t,w->i,apart?AIOS_TRANSFER_FROM_DEVICE:AIOS_TRANSFER_WITHIN,&down,1,&e))==AIOS_BUSY)rig_nap();
        if(rc!=AIOS_OK){w->failed=2;break;}
        while(atomic_load(&e.n)<2)rig_nap();
        if(!all_are(bytes_of(t,out),4096,(uint8_t)(w->which*30+round)))w->failed=3;
        rig_release(&t->r,in,NULL);rig_release(&t->r,mid,NULL);rig_release(&t->r,out,NULL);
    }
    return NULL;
}
static void test_threads(uint32_t i) {
    atomic_store(&rig_live_clock,1);
    bench t;open_bench(&t,1);
    AWAIT((measure(&t),status(&t,i).live));
    CHECK(make_queue(&t,i)==AIOS_OK);
    pthread_t id[6];worker_ w[6];
    for(uint32_t k=0;k<6;k++){w[k]=(worker_){&t,i,k,0};MUST(pthread_create(&id[k],NULL,work,&w[k])==0);}
    for(uint32_t k=0;k<6;k++){MUST(pthread_join(id[k],NULL)==0);CHECK(!w[k].failed);}
    aios_devices_stats s=rig_devices(&t.r);
    CHECK(s.submitted==360 && s.completed==360 && !s.failed && !s.duplicates && s.threads==1);
    AWAIT(rig_devices(&t.r).allocations==0);
    close_bench(&t);
    atomic_store(&rig_live_clock,0);
}
static void test_device(uint32_t i) {
    bench t;open_bench(&t,0);measure(&t);
    CHECK(status(&t,i).live);
    test_copies(&t,i);test_own_work(&t,i);test_import(&t,i);
    CHECK(rig_devices(&t.r).allocations==0 && !about(&t,i).allocations);
    close_bench(&t);
    open_bench(&t,0);measure(&t);test_lent(&t,i);
    test_threads(i);
}

/* --- what only an imitation does ------------------------------------------------------------------- */
static void test_absence(void) {
    aios_vulkan *c=(aios_vulkan*)&plan;char why[160];aios_vulkan_config q=which;
    q.loader="libaios-no-such-library.so.1";
    CHECK(aios_vulkan_create(&q,&c,why,sizeof(why))==AIOS_REFUSED && !c && strstr(why,"cannot be loaded"));
    q.loader="libm.so.6";CHECK(aios_vulkan_create(&q,&c,why,sizeof(why))==AIOS_REFUSED && strstr(why,"not a Vulkan loader"));
    q=which;q.reserved=1;CHECK(aios_vulkan_create(&q,&c,why,sizeof(why))==AIOS_INVALID);
    fresh();plan.version=0;set();CHECK(aios_vulkan_create(&which,&c,why,sizeof(why))==AIOS_REFUSED && strstr(why,"older than 1.1"));
    fresh();plan.instance_error=VK_ERROR_INCOMPATIBLE_DRIVER;set();
    CHECK(aios_vulkan_create(&which,&c,why,sizeof(why))==AIOS_REFUSED && strstr(why,"no Vulkan driver is installed"));
    plan.instance_error=VK_ERROR_INITIALIZATION_FAILED;set();
    CHECK(aios_vulkan_create(&which,&c,why,sizeof(why))==AIOS_REFUSED && strstr(why,"VkResult -3"));
    fresh();plan.devices=0;set();CHECK(aios_vulkan_create(&which,&c,why,sizeof(why))==AIOS_REFUSED && strstr(why,"no Vulkan device"));
    nothing_left();
    /* Software is left out unless it is asked for. */
    fresh();q=which;q.software=0;aios_backend b;uint32_t n=0;
    CHECK(aios_vulkan_create(&q,&c,why,sizeof(why))==AIOS_OK && aios_vulkan_backend(c,&b)==AIOS_OK && b.count(b.context,&n)==AIOS_OK && n==2);
    CHECK(aios_vulkan_destroy(c)==AIOS_OK && aios_vulkan_destroy(NULL)==AIOS_INVALID);
    nothing_left();
}
static void test_discovery(void) {
    fresh();
    bench t;open_bench(&t,0);
    CHECK(t.n==3);
    aios_device_info a=info(&t,0),b=info(&t,1),c=info(&t,2);aios_vulkan_device x=about(&t,0),y=about(&t,1);
    CHECK(!strcmp(a.name,"Mock graphics card") && !strcmp(a.backend,"vulkan") && a.device_class==AIOS_DEVICE_DISCRETE && a.unified==AIOS_SUPPORT_NO);
    CHECK(a.vendor_id==0x10de && a.product_id==0x2c31 && b.device_class==AIOS_DEVICE_INTEGRATED && b.unified==AIOS_SUPPORT_YES);
    CHECK(c.device_class==AIOS_DEVICE_VIRTUAL && about(&t,2).software && !(c.known&AIOS_KNOWN_VENDOR) && memcmp(a.identity,b.identity,16));
    /* Three heaps, two memories: the window is part of the first, and is not counted again. */
    CHECK(x.heaps==3 && x.heap[0].domain==-1 && x.heap[0].device_local && x.heap[1].domain==0 && x.heap[2].domain==1 && !x.heap[2].device_local);
    CHECK(a.domains==2 && a.domain[0].kind==AIOS_DOMAIN_DEVICE && a.domain[0].total_bytes==16*GIB && a.domain[0].host_access==AIOS_SUPPORT_NO);
    CHECK(a.domain[1].kind==AIOS_DOMAIN_PINNED && a.domain[1].total_bytes==32*GIB && a.domain[1].host_access==AIOS_SUPPORT_YES);
    CHECK(b.domains==1 && b.domain[0].kind==AIOS_DOMAIN_UNIFIED && b.domain[0].host_access==AIOS_SUPPORT_YES);
    /* Families that neither compute nor copy are left out. */
    CHECK(a.engines==3 && x.family[0]==0 && x.family[1]==2 && x.family[2]==3 && a.engine[0].queues==8 && a.engine[1].queues==2);
    CHECK(a.engine[0].kinds==3 && a.engine[2].kinds==AIOS_QUEUE_TRANSFER && b.engines==1 && b.engine[0].queues==1);
    /* What a device lacks is said. */
    CHECK(x.timeline && x.budget && x.import_alignment==4096 && a.synchronization&AIOS_SYNC_TIMELINE);
    CHECK(!y.timeline && !y.budget && !y.import_alignment && b.synchronization==(AIOS_SYNC_QUERY|AIOS_SYNC_WAIT));
    aios_device_status s=status(&t,0),u=status(&t,1);
    CHECK(s.sample.available_known==3 && s.sample.available_bytes[0]==8*GIB && s.sample.available_bytes[1]==16*GIB && !u.sample.available_known);
    /* One native queue for each: when they are used up there is no more. */
    aios_queue q[3];aios_queue_spec qs={t.device[0],1,4,0,0};measure(&t);
    CHECK(aios_queue_create(t.r.d,&qs,&q[0])==AIOS_OK && aios_queue_create(t.r.d,&qs,&q[1])==AIOS_OK && aios_queue_create(t.r.d,&qs,&q[2])==AIOS_REFUSED);
    aios_queue_info f,g;CHECK(aios_queue_describe(t.r.d,q[0],&f)==AIOS_OK && aios_queue_describe(t.r.d,q[1],&g)==AIOS_OK && f.native.word[0]!=g.native.word[0]);
    CHECK(aios_queue_destroy(t.r.d,q[0])==AIOS_OK && aios_queue_create(t.r.d,&qs,&q[0])==AIOS_OK && about(&t,0).queues==2);
    CHECK(aios_vulkan_destroy(t.c)==AIOS_BUSY);
    CHECK(aios_queue_destroy(t.r.d,q[0])==AIOS_OK && aios_queue_destroy(t.r.d,q[1])==AIOS_OK);
    close_bench(&t);
}
static void fail_at(const char *name,int after,int times,int result){plan.fail=name;plan.after=after;plan.times=times;plan.result=result;set();}
static void test_failures(void) {
    for(uint32_t i=0;i<2;i++) {
        fresh();bench t;open_bench(&t,0);measure(&t);
        aios_native m;void *h;ends e={0};
        /* Every step of making something fails once: nothing is left of it, and it works afterwards. */
        fail_at("vkCreateDevice",0,1,VK_ERROR_INITIALIZATION_FAILED);
        CHECK(make_queue(&t,i)==AIOS_VULKAN_ERROR(VK_ERROR_INITIALIZATION_FAILED) && !look().devices);
        static const char *const steps[]={"vkCreateBuffer","vkAllocateMemory","vkBindBufferMemory","vkMapMemory"};
        for(int k=0;k<4;k++) {
            if(k==3 && !i)continue;                                                /* that memory is not mapped */
            fail_at(steps[k],0,1,VK_ERROR_OUT_OF_DEVICE_MEMORY);
            CHECK(t.b.allocate(t.b.context,i,0,4096,256,&m,&h)==AIOS_NOMEM && !look().buffers && !look().memories && !about(&t,i).allocations);
        }
        fail_at("vkMapMemory",0,1,-1000069000);
        CHECK(t.b.allocate(t.b.context,i,i?0:1,4096,256,&m,&h)==-1000069000 && !look().memories);
        CHECK(t.b.allocate(t.b.context,i,0,64*GIB,256,&m,&h)==AIOS_NOMEM && t.b.allocate(t.b.context,i,2,1,1,&m,&h)==AIOS_INVALID);
        static const char *const parts[]={"vkCreateCommandPool","vkCreateSemaphore"};
        for(int k=0;k<(i?1:2);k++) {
            fail_at(parts[k],0,1,VK_ERROR_OUT_OF_HOST_MEMORY);
            CHECK(make_queue(&t,i)==AIOS_NOMEM && !look().pools && !look().semaphores && !about(&t,i).queues);
        }
        CHECK(make_queue(&t,i)==AIOS_OK);
        aios_allocation a=take(&t,t.memory[i],4096),b=take(&t,t.memory[i],4096);aios_transfer c={at(a,0),at(b,0),4096};
        static const char *const ways[]={"vkAllocateCommandBuffers","vkCreateFence","vkResetFences","vkBeginCommandBuffer","vkEndCommandBuffer","vkQueueSubmit"};
        const uint64_t copied=look().copies;
        for(int k=0;k<6;k++) {
            if(!i && (k==1 || k==2))continue;                                      /* it has timelines instead */
            if(k==2) {                                                             /* the fence is there from then on */
                fail_at(NULL,0,0,0);CHECK(copy(&t,i,AIOS_TRANSFER_WITHIN,&c,1,&e)==AIOS_OK);wait_for(&t,&e,1);atomic_store(&e.n,0);
            }
            fail_at(ways[k],0,1,VK_ERROR_OUT_OF_HOST_MEMORY);
            CHECK(copy(&t,i,AIOS_TRANSFER_WITHIN,&c,1,&e)==AIOS_NOMEM && !about(&t,i).submissions && look().copies==copied+(i && k>1));
        }
        CHECK(copy(&t,i,AIOS_TRANSFER_WITHIN,&c,1,&e)==AIOS_OK);wait_for(&t,&e,1);
        /* Asking fails: nothing is known, so nothing has ended. */
        fail_at(i?"vkGetFenceStatus":"vkGetSemaphoreCounterValue",0,3,VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK(copy(&t,i,AIOS_TRANSFER_WITHIN,&c,1,&e)==AIOS_OK && !rig_step(&t.r) && atomic_load(&e.n)==1);wait_for(&t,&e,2);
        /* The work was submitted, its end was not: it is waited for, and does not count as submitted. */
        aios_queue_info q;aios_native f;CHECK(aios_queue_describe(t.r.d,t.queue[i],&q)==AIOS_OK);
        const VkSubmitInfo none={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO};
        fail_at("vkQueueSubmit",1,1,VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK(aios_vulkan_submit(t.c,i,q.native,&none,1,&f)==AIOS_NOMEM && !about(&t,i).submissions);
        fail_at(NULL,0,0,0);
        rig_release(&t.r,a,NULL);rig_release(&t.r,b,NULL);
        close_bench(&t);
    }
}
/* later: some of the work is still running when the loss is noticed. */
static void test_loss(int later) {
    for(uint32_t i=0;i<2;i++) {
        fresh();bench t;open_bench(&t,0);measure(&t);
        const uint32_t other=1-i;ends e={0},o={0};
        CHECK(make_queue(&t,i)==AIOS_OK && make_queue(&t,other)==AIOS_OK);
        aios_allocation a=take(&t,t.memory[i],4096),b=take(&t,t.memory[i],4096),x=take(&t,t.memory[other],4096),y=take(&t,t.memory[other],4096);
        aios_transfer c={at(a,0),at(b,0),4096},d={at(x,0),at(y,0),4096};
        plan.hold=3;set();
        CHECK(copy(&t,i,AIOS_TRANSFER_WITHIN,&c,1,&e)==AIOS_OK && copy(&t,other,AIOS_TRANSFER_WITHIN,&d,1,&o)==AIOS_OK && !rig_step(&t.r));
        const uint64_t done=look().copies;
        CHECK(aios_allocation_release(t.r.d,NULL,a)==AIOS_OK);
        mock->lose((int)i,later);
        if(later) {
            /* Nobody has said so yet. The next submission hears it. */
            CHECK(!rig_step(&t.r) && !about(&t,i).broken && copy(&t,i,AIOS_TRANSFER_WITHIN,&(aios_transfer){at(b,0),at(b,2048),1024},1,&e)==AIOS_LOST);
        }
        wait_for(&t,&e,1);
        CHECK(e.last.outcome==AIOS_TASK_FAILED && e.last.code==AIOS_LOST && status(&t,i).state==AIOS_DEVICE_GONE && look().copies==done);
        (void)rig_step(&t.r);
        CHECK(!about(&t,i).submissions && about(&t,i).allocations==1 && !atomic_load(&o.n));
        plan.hold=0;set();wait_for(&t,&o,1);
        CHECK(o.last.outcome==AIOS_TASK_COMPLETED && copy(&t,other,AIOS_TRANSFER_WITHIN,&d,1,&o)==AIOS_OK);wait_for(&t,&o,2);
        /* The device comes back only when nothing of before is left, and then as another one. */
        uint32_t found=7;
        CHECK(aios_devices_scan(t.r.d,&found)==AIOS_OK && !found && about(&t,i).broken);
        rig_release(&t.r,b,NULL);CHECK(aios_queue_destroy(t.r.d,t.queue[i])==AIOS_OK && !about(&t,i).allocations);
        CHECK(aios_devices_scan(t.r.d,&found)==AIOS_OK && found==1 && !about(&t,i).broken && !about(&t,i).active);
        aios_device old=t.device[i],all[9];uint32_t many;
        CHECK(aios_device_remove(t.r.d,old)==AIOS_OK && aios_devices_list(t.r.d,all,9,&many)==AIOS_OK && many==4);
        for(uint32_t k=1;k<many;k++)if(all[k].slot!=t.device[other].slot && all[k].slot!=t.device[2].slot)t.device[i]=all[k];
        aios_device_limits l=RIG_LIMITS;l.max_sample_age_ns=UINT64_C(4000000000);l.unmeasured=1;
        CHECK(aios_device_set_limits(t.r.d,t.device[i],&l)==AIOS_OK && aios_device_domain(t.r.d,t.device[i],0,&t.memory[i])==AIOS_OK);
        measure(&t);measure(&t);
        CHECK(status(&t,i).live && make_queue(&t,i)==AIOS_OK);
        a=take(&t,t.memory[i],4096);b=take(&t,t.memory[i],4096);c=(aios_transfer){at(a,0),at(b,0),4096};
        CHECK(copy(&t,i,AIOS_TRANSFER_WITHIN,&c,1,&e)==AIOS_OK);wait_for(&t,&e,2);
        CHECK(e.last.outcome==AIOS_TASK_COMPLETED);
        rig_release(&t.r,a,NULL);rig_release(&t.r,b,NULL);rig_release(&t.r,x,NULL);rig_release(&t.r,y,NULL);
        close_bench(&t);
    }
}

int main(int argc,char **argv) {
    const char *how=argc>1?argv[1]:"";
    if(!*how)which.loader=MOCK_VULKAN_LIBRARY;
    void *l=dlopen(*how?"libvulkan.so.1":MOCK_VULKAN_LIBRARY,RTLD_NOW|RTLD_LOCAL),*f;
    if(!l){(void)printf("SUITE=vulkan_%s RESULT=NOT_TESTED (%s)\n",how,dlerror());return *how?77:1;}
    f=dlsym(l,"vkGetInstanceProcAddr");memcpy(&get,&f,sizeof(f));
    if(!*how) {
        const mock_vulkan_calls *(*control)(void);
        f=dlsym(l,"mock_vulkan_control");memcpy(&control,&f,sizeof(f));MUST(f!=NULL);mock=control();
        test_absence();test_discovery();
        for(uint32_t i=0;i<3;i++){fresh();test_device(i);}
        test_failures();test_loss(0);test_loss(1);
        SUITE_END("vulkan");
        return 0;
    }
    const int software=!strcmp(how,"software");which.software=(uint32_t)software;
    aios_vulkan *c;char why[160];aios_vulkan_device d;
    if(aios_vulkan_create(&which,&c,why,sizeof(why))!=AIOS_OK){(void)printf("SUITE=vulkan_%s RESULT=NOT_TESTED (%s)\n",how,why);return 77;}
    uint32_t i=0;while(aios_vulkan_describe(c,i,&d)==AIOS_OK && d.software!=(uint32_t)software)i++;
    aios_backend b;aios_device_info n;MUST(aios_vulkan_backend(c,&b)==AIOS_OK);
    if(!d.api_version){(void)printf("SUITE=vulkan_%s RESULT=NOT_TESTED (no such device)\n",how);MUST(aios_vulkan_destroy(c)==AIOS_OK);return 77;}
    MUST(b.describe(b.context,i,&n)==AIOS_OK && aios_vulkan_destroy(c)==AIOS_OK);
    (void)printf("DEVICE=%s SOFTWARE=%u VULKAN=%u.%u TIMELINE=%u BUDGET=%u IMPORT_ALIGNMENT=%u HEAPS=%u ENGINES=%u\n",n.name,d.software,
        d.api_version>>22&0x7f,d.api_version>>12&0x3ff,d.timeline,d.budget,d.import_alignment,d.heaps,d.engines);
    test_device(i);
    SUITE_END(software?"vulkan_software":"vulkan_hardware");
}
