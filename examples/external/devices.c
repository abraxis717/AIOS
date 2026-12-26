/* What a program finds out about devices, and a copy to each of them and back.
 *
 *   devices [ADAPTER[:OPTIONS]]...     cuda, vulkan, or the file of another one
 *
 * It uses the interface that is the same for all of them, so it knows no driver. Without an
 * adapter, or without a device, it shows the processor and is content. */
#define _POSIX_C_SOURCE 200809L
#include <aios/instance.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define SECOND UINT64_C(1000000000)
#define MIB (UINT64_C(1)<<20)
#define NEED(call) do {int rc_=(call);if(rc_!=AIOS_OK){fprintf(stderr,#call ": status %d\n",rc_);return 1;}} while(0)
static const char *const classes[]={"unknown","processor","with memory of its own","uses the memory of the system","software","simulated"};
static const char *const kinds[]={"unknown","system","device","unified","pinned"};
static const char *const support[]={"unknown","no","yes"};
static const char *in_mib(uint64_t bytes,int known,char *to,size_t n) {
    if(known)(void)snprintf(to,n,"%" PRIu64 " MiB",bytes/MIB);else (void)snprintf(to,n,"unknown");     /* not 0 */
    return to;
}
static int show(aios_devices *d,aios_device id) {
    aios_device_info i;aios_device_status s;char a[32],b[32];
    NEED(aios_device_describe(d,id,&i));NEED(aios_device_get_status(d,id,&s));
    printf("%s [%s], %s\n  unified memory: %s, copies between devices: %s\n",i.name,i.backend[0]?i.backend:"host",
           classes[i.device_class<6?i.device_class:0],support[i.unified<3?i.unified:0],support[i.peer_transfers<3?i.peer_transfers:0]);
    printf("  entitlement: %s, %u at once\n",s.live?"live":"none",s.entitlement.operations);
    for(uint32_t k=0;k<i.domains;k++) {
        aios_domain m;aios_domain_status t;
        if(aios_device_domain(d,id,k,&m)!=AIOS_OK || aios_domain_get_status(d,m,&t)!=AIOS_OK)continue;
        printf("  memory %u, %s: %s, available %s; may hold %" PRIu64 " MiB, holds %" PRIu64 "%s\n",k,kinds[t.info.kind<5?t.info.kind:0],
               in_mib(t.info.total_bytes,t.info.known&AIOS_KNOWN_TOTAL,a,sizeof(a)),in_mib(t.available_bytes,t.known&AIOS_KNOWN_AVAILABLE,b,sizeof(b)),
               t.budget_bytes/MIB,t.committed_bytes/MIB,t.coupled?" (counted with the memory of the system)":"");
    }
    return 0;
}
/* Each copy is a request; the second starts when the first is over, not when it is submitted. */
typedef struct {aios_devices *d;aios_queue queue;aios_transfer_direction way;aios_transfer what;} step;
static int copy(void *user,aios_lane_view *lane) {
    const step *s=user;aios_operation id;
    aios_operation_spec o={.queue=s->queue,.context=lane->context,.flags=AIOS_OPERATION_WAIT,.lane=lane};
    const int rc=aios_operation_transfer(s->d,&o,s->way,&s->what,1,&id);
    return rc==AIOS_OK?AIOS_TASK_SUBMITTED:rc==AIOS_BUSY?AIOS_TASK_DEFER:rc<0?rc:-100;
}
static aios_allocation take(aios_devices *d,aios_domain where,aios_drone owner,uint64_t bytes) {
    aios_allocation a={0};
    const aios_allocation_spec s={.domain=where,.bytes=bytes,.purpose=AIOS_ALLOCATION_PRIVATE,.owner=owner};
    const int rc=aios_allocation_create(d,&s,&a);if(rc!=AIOS_OK)fprintf(stderr,"no memory there: status %d\n",rc);
    return a;
}
static int there_and_back(const aios_instance_parts *part,aios_devices *d,aios_device id) {
    enum {WORDS=65536,BYTES=WORDS*4};
    aios_device_info info;aios_domain memory,near;aios_queue q;aios_drone context;aios_request r[2];aios_completion c;aios_device_status s;
    /* It is used after two good measurements, which the runtime makes together with those of the host. */
    for(int k=0;k<100;k++) {
        NEED(aios_device_get_status(d,id,&s));if(s.live)break;
        (void)nanosleep(&(struct timespec){0,50000000},NULL);
    }
    if(!s.live){printf("  not entitled: state %u, reason %u\n",s.state,s.reason);return 0;}
    NEED(aios_context_admit(part->authority,&(aios_context_config){0},&context));
    NEED(aios_queue_create(d,&(aios_queue_spec){.device=id,.capacity=4},&q));
    /* The host's ends lie in memory that both reach, which every adapter can copy from. Some also
       take any address of the host, and others none. */
    NEED(aios_device_describe(d,id,&info));NEED(aios_device_domain(d,id,0,&memory));
    uint32_t k=0;while(k<info.domains && info.domain[k].host_access!=AIOS_SUPPORT_YES)k++;
    if(k==info.domains){printf("  nothing that the host reaches\n");NEED(aios_queue_destroy(d,q));NEED(aios_context_retire(part->authority,context));return 0;}
    NEED(aios_device_domain(d,id,k,&near));
    const aios_allocation out=take(d,near,context,BYTES),there=take(d,memory,context,BYTES),in=take(d,near,context,BYTES);void *a,*z;
    NEED(aios_allocation_host(d,out,&a));NEED(aios_allocation_host(d,in,&z));
    for(uint32_t i=0;i<WORDS;i++){((uint32_t*)a)[i]=i*2654435761u;((uint32_t*)z)[i]=0;}
    step to={d,q,k?AIOS_TRANSFER_TO_DEVICE:AIOS_TRANSFER_WITHIN,{{.allocation=out},{.allocation=there},BYTES}},
         from={d,q,k?AIOS_TRANSFER_FROM_DEVICE:AIOS_TRANSFER_WITHIN,{{.allocation=there},{.allocation=in},BYTES}};
    aios_request_spec w={.context=context,.run=copy,.user=&to,.width=1,.flags=AIOS_TASK_EXTERNAL|AIOS_TASK_DEFERRABLE};
    NEED(aios_async_submit(part->async,&w,&r[0]));
    w.user=&from;w.after_count=1;w.after[0]=r[0];NEED(aios_async_submit(part->async,&w,&r[1]));
    for(int i=0;i<2;i++){NEED(aios_async_wait(part->async,r[i],30*SECOND,&c));if(c.outcome!=AIOS_TASK_COMPLETED){fprintf(stderr,"a copy ended with %d\n",c.code);return 1;}}
    const int same=!memcmp(a,z,BYTES);
    NEED(aios_queue_destroy(d,q));
    NEED(aios_context_retire(part->authority,context));     /* its memory on the device goes with it */
    printf("  256 KiB there and back: %s\n",same?"the same":"NOT the same");
    return !same;
}
int main(int argc,char **argv) {
    aios_profile profile;aios_instance *runtime;aios_instance_parts part;aios_devices *d;
    aios_profile_defaults(&profile);
    NEED(aios_instance_open(&profile,&runtime));
    /* Before the first context: devices want to hear of their ends. */
    NEED(aios_instance_devices(runtime,NULL,&d));NEED(aios_instance_get(runtime,&part));
    aios_device_limits limits;aios_device_limits_defaults(&limits);limits.memory_bytes=16*MIB;limits.unmeasured=1;
    for(int i=1;i<argc;i++) {
        char name[512],why[200];uint32_t found=0;(void)snprintf(name,sizeof(name),"%s",argv[i]);
        char *options=strchr(name,':');if(options)*options++=0;
        const int rc=aios_instance_load_backend(runtime,name,options,&limits,&found,why,sizeof(why));
        if(rc!=AIOS_OK)printf("going on without: %s\n",why[0]?why:name);
    }
    NEED(aios_instance_wait(runtime,30*SECOND));
    aios_device all[17];uint32_t n=0;int bad=0;
    NEED(aios_devices_list(d,all,17,&n));
    for(uint32_t i=0;i<n && i<17;i++) {
        bad|=show(d,all[i]);
        if(i)bad|=there_and_back(&part,d,all[i]);
    }
    printf("%u device%s besides the processor\n",n-1,n==2?"":"s");
    NEED(aios_instance_close(runtime,0));
    return bad;
}
