/* aios-device-qualify: has one device work through its adapter and the runtime, within a
 * small budget, and says what it saw as NAME=VALUE.
 *
 *   aios-device-qualify --backend NAME [--options TEXT] [--device N] [--memory 16M] [--rounds 256]
 *
 * It allocates on the device up to the budget, copies and compares, has it compute and
 * compares with the processor, takes the entitlement away and gives it back, and counts
 * at the end. It never provokes the loss of a device and leaves nothing behind. Leaves
 * with 0: PASS, 1: FAIL, 77: there is no such device, 2: usage. */
#define _POSIX_C_SOURCE 200809L
#include "aios/device.h"
#include "aios/host.h"
#include "kernels.h"
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MIB (UINT64_C(1)<<20)
#define SECOND UINT64_C(1000000000)
#define DEPTH 16
#define SMALL 1000
static int failures;
static int check(const char *name,int ok){(void)printf("%s=%s\n",name,ok?"PASS":"FAIL");failures+=!ok;return ok;}
static void stop(const char *what,int rc){(void)printf("STOPPED_AT=%s\nSTATUS=%d\nRESULT=FAIL\n",what,rc);(void)fflush(stdout);_Exit(1);}
#define TRY(call) do {const int rc_=(call);if(rc_!=AIOS_OK)stop(#call,rc_);} while(0)
static uint64_t now(void){struct timespec t;(void)clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*SECOND+(uint64_t)t.tv_nsec;}
static void nap(uint64_t ns){(void)nanosleep(&(struct timespec){(time_t)(ns/SECOND),(long)(ns%SECOND)},NULL);}

/* --- a runtime around it --------------------------------------------------------- */
static aios_platform platform;static aios_thread_ops threads;
static aios_authority *authority;static aios_registry *registry;static aios_ledger *ledger;static aios_fms *fms;static aios_host_sampler *sampler;
static aios_devices *devices;static aios_device host,device;static aios_device_info info;static aios_device_limits limits;
static aios_domain memory,near;static aios_queue queue;
/* What the control service does in a program that has one: measures the host and the devices.
   Nothing here runs on a lane of the runtime, so it does not matter how busy others keep the
   processors, and only the memory of the host counts. */
static atomic_int governing;
static void govern_once(void) {
    aios_resource_sample s;aios_entitlement e;uint64_t t;
    if(aios_host_sampler_sample(sampler,&s,NULL)==AIOS_OK && platform.monotonic_ns(platform.context,&t)==0) {
        s.external_busy_cores=0;(void)aios_fms_tick(fms,&s,NULL,t,&e);
    }
    (void)aios_devices_observe(devices);
}
static void *govern(void *none){while(atomic_load(&governing)){govern_once();nap(SECOND/10);}return none;}
static void runtime_open(uint64_t budget) {
    TRY(aios_host_platform(&platform));TRY(aios_posix_threads(&threads));
    TRY(aios_authority_create_lanes(&platform,1,&authority));
    TRY(aios_registry_create(&platform,1,&registry));TRY(aios_registry_bind(registry,authority));
    TRY(aios_ledger_create(&platform,1024,2*budget+16*MIB,&ledger));TRY(aios_ledger_bind(ledger,authority));
    aios_fms_config c;memset(&c,0,sizeof(c));
    c.governor=(aios_governor_config){.memory_cap_bytes=2*budget+16*MIB,.host_reserve_bytes=64*MIB,.state_bytes_per_drone=4096,
        .scratch_bytes_per_lane=65536,.max_drones=1,.max_lanes=1,.recovery_samples=1,.cores_per_lane=0.25,.max_batch=1};
    c.max_sample_age_ns=5*SECOND;
    TRY(aios_fms_create(&c,authority,&fms));
    aios_host_config h;memset(&h,0,sizeof(h));h.validity_ns=5*SECOND;h.min_window_ns=SECOND/10;
    TRY(aios_host_sampler_create(&platform,&h,&sampler));
    aios_devices_config d;aios_devices_defaults(&d);
    TRY(aios_devices_create(&threads,&d,fms,&devices));
}

/* --- numbers ----------------------------------------------------------------------- */
static int upwards(const void *a,const void *b){const uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b;return (x>y)-(x<y);}
static void percentiles(const char *name,uint64_t *t,size_t n) {
    qsort(t,n,sizeof(*t),upwards);
    (void)printf("%s_P50_P95_P99=%" PRIu64 "/%" PRIu64 "/%" PRIu64 "\n",name,t[n/2],t[n*95/100],t[n*99/100]);
}
typedef struct {atomic_uint n,bad;_Atomic uint64_t over;} ends;
static void ended(void *user,const aios_operation_result *r) {
    ends *e=user;
    if(r->outcome!=AIOS_TASK_COMPLETED)atomic_fetch_add(&e->bad,1);
    atomic_store(&e->over,now());atomic_fetch_add(&e->n,1);
}
static int wait_for(ends *e,uint32_t n,uint64_t ns) {
    const uint64_t until=now()+ns;
    while(atomic_load(&e->n)<n && now()<until)nap(2000);
    return atomic_load(&e->n)>=n;
}
/* Memory that the host reaches is the host's too. While the host has no budget, because its own
   memory is short, the answer says nothing about the device. */
static uint32_t host_without;
static int host_has(void){aios_device_status h;TRY(aios_device_get_status(devices,host,&h));return h.live;}
static int ask(aios_domain d,uint64_t bytes,aios_allocation *a) {
    aios_allocation_spec s={.domain=d,.bytes=bytes,.purpose=AIOS_ALLOCATION_PRIVATE};
    for(const uint64_t until=now()+30*SECOND;;) {
        const int before=host_has(),rc=aios_allocation_create(devices,&s,a);
        if(rc!=AIOS_REFUSED || (before && host_has()) || now()>until)return rc;
        host_without++;nap(SECOND/20);
    }
}
static aios_allocation take(aios_domain d,uint64_t bytes){aios_allocation a;TRY(ask(d,bytes,&a));return a;}
static void give(aios_allocation a){TRY(aios_allocation_release(devices,NULL,a));}
static uint32_t *seen(aios_allocation a){void *p;TRY(aios_allocation_host(devices,a,&p));return p;}
static uint32_t pattern(uint32_t seed,uint32_t i){uint32_t x=(i+seed)*2654435761u;return x^x>>15;}
static int together;                       /* the host sees the memory of the device itself */
static int copy(aios_transfer_direction way,aios_allocation a,aios_allocation b,uint64_t bytes,ends *e) {
    aios_operation o;aios_operation_spec s={.queue=queue,.done=ended,.user=e};
    aios_transfer t={{.allocation=a},{.allocation=b},bytes};
    return aios_operation_transfer(devices,&s,together?AIOS_TRANSFER_WITHIN:way,&t,1,&o);
}

/* --- what is looked at --------------------------------------------------------------- */
static void show_available(const char *when) {
    aios_domain_status d;nap(300000000);TRY(aios_domain_get_status(devices,memory,&d));
    if(d.known&AIOS_KNOWN_AVAILABLE)(void)printf("DEVICE_AVAILABLE_BYTES_%s=%" PRIu64 "\n",when,d.available_bytes);
    else (void)printf("DEVICE_AVAILABLE_BYTES_%s=NOT_REPORTED\n",when);
}
static void budget_is_kept(uint64_t budget) {
    aios_allocation a[4],more;aios_domain_status d;
    show_available("BEFORE");
    for(int i=0;i<4;i++)a[i]=take(memory,budget/4);
    const int refused=ask(memory,budget/4,&more)==AIOS_REFUSED;
    TRY(aios_domain_get_status(devices,memory,&d));
    check("BUDGET_REACHED",d.committed_bytes==budget);check("BUDGET_NOT_EXCEEDED",refused);
    /* The computer's own memory is charged to its ledger once, that of a card not at all. */
    aios_ledger_class c;TRY(aios_ledger_get_class(ledger,AIOS_MEMORY_DEVICE,&c));
    (void)printf("CHARGED_TO_THE_COMPUTER_BYTES=%" PRIu64 "\n",c.committed);check("COUNTED_ONCE",c.committed==(d.coupled?budget:0));
    show_available("WITH_BUDGET_IN_USE");
    for(int i=0;i<4;i++)give(a[i]);
    TRY(aios_domain_get_status(devices,memory,&d));check("BUDGET_RETURNED",!d.committed_bytes);
}
static void copies(uint64_t budget) {
    static const uint64_t sizes[]={4096,65536,MIB,16*MIB,256*MIB};static uint64_t up[200],down[200];
    int same=1,ok=1;
    for(size_t k=0;k<sizeof(sizes)/sizeof(sizes[0]) && sizes[k]<=budget/4;k++) {
        const uint64_t n=sizes[k];const uint32_t rounds=n<=65536?200:n<=MIB?50:10;
        aios_allocation in=take(near,n),mid=take(memory,n),out=take(near,n);
        uint32_t *a=seen(in),*z=seen(out);
        for(uint32_t r=0;r<rounds && ok;r++) {
            ends e={0};uint64_t t=now();
            for(uint32_t i=0;i<n/4;i+=r?1021:1)a[i]=pattern(r,i);
            if(!r)memset(z,0,n);
            t=now();ok=copy(AIOS_TRANSFER_TO_DEVICE,in,mid,n,&e)==AIOS_OK && wait_for(&e,1,10*SECOND);
            up[r]=ok?atomic_load(&e.over)-t:0;if(!ok)break;
            t=now();ok=copy(AIOS_TRANSFER_FROM_DEVICE,mid,out,n,&e)==AIOS_OK && wait_for(&e,2,10*SECOND) && !atomic_load(&e.bad);
            down[r]=ok?atomic_load(&e.over)-t:0;
            same=same && ok && !memcmp(a,z,n);
        }
        if(!ok)stop("a copy",0);
        char name[64];
        (void)snprintf(name,sizeof(name),"COPY_%" PRIu64 "_KIB_TO_DEVICE_NS",n/1024);percentiles(name,up,rounds);
        (void)snprintf(name,sizeof(name),"COPY_%" PRIu64 "_KIB_FROM_DEVICE_NS",n/1024);percentiles(name,down,rounds);
        (void)printf("COPY_%" PRIu64 "_KIB_MIB_PER_S=%.0f\n",n/1024,(double)n/(double)MIB/((double)up[rounds/2]/1e9));
        give(in);give(mid);give(out);
    }
    check("COPIES_IDENTICAL",same);
}
static void small_ones(void) {
    static uint64_t begun[SMALL],latency[SMALL];static ends e[SMALL];
    aios_allocation a=take(memory,8192),b=take(memory,8192);uint32_t done=0;int ok=1;
    for(uint32_t i=0;i<SMALL && ok;i++) {
        for(;;) {
            const uint64_t t=now();aios_operation o;aios_operation_spec s={.queue=queue,.done=ended,.user=&e[i]};
            aios_transfer c={{.allocation=a,.offset=(i%64)*64},{.allocation=b,.offset=(i%64)*64},64};
            const int rc=aios_operation_transfer(devices,&s,AIOS_TRANSFER_WITHIN,&c,1,&o);
            if(rc==AIOS_OK){latency[i]=t;begun[i]=now()-t;break;}
            if(rc!=AIOS_BUSY){ok=0;break;}
            nap(2000);
        }
    }
    for(uint32_t i=0;i<SMALL && ok;i++)ok=wait_for(&e[i],1,10*SECOND);
    nap(1000000);
    for(uint32_t i=0;i<SMALL && ok;i++){latency[i]=atomic_load(&e[i].over)-latency[i];done+=atomic_load(&e[i].n)==1 && !atomic_load(&e[i].bad);}
    check("EVERY_END_TOLD_ONCE",done==SMALL);
    percentiles("SMALL_SUBMISSION_NS",begun,SMALL);percentiles("SMALL_SUBMISSION_TO_END_NS",latency,SMALL);
    give(a);give(b);
}
static void compute(const device_kernel *k,const aios_backend_loaded *loaded,void *adapter,uint32_t index,uint32_t engine,uint64_t budget,uint32_t rounds) {
    char why[200]="";void *kernel;
    if(!k){(void)printf("COMPUTE=NOT_TESTED\nCOMPUTE_REASON=this program was built without a computation for it\n");return;}
    const int rc=k->open(loaded,adapter,index,engine,&kernel,why,sizeof(why));
    if(rc!=AIOS_OK){(void)printf("COMPUTE=NOT_TESTED\nCOMPUTE_REASON=%s (%d)\n",why,rc);return;}
    uint32_t n=(uint32_t)(budget/4/4);if(n>1u<<20)n=1u<<20;
    aios_allocation in=take(near,n*4ull),x=take(memory,n*4ull);uint32_t *a=seen(in),*expected=malloc(n*4ull);
    if(!expected)stop("memory of the host",0);
    static uint64_t whole[20],inside[20];uint64_t cpu=UINT64_MAX;int same=1;
    for(int r=0;r<20 && same;r++) {
        ends e={0};aios_native q,m,f;aios_queue_info qi;aios_operation o;
        for(uint32_t i=0;i<n;i++)expected[i]=a[i]=pattern((uint32_t)r,i);
        uint64_t t=now();
        if(r<3) {
            for(uint32_t i=0;i<n;i++){uint32_t v=expected[i];for(uint32_t j=0;j<rounds;j++)v=v*KERNEL_A+KERNEL_C;expected[i]=v;}
            t=now()-t;if(t<cpu)cpu=t;
        } else {
            /* The same thing in one step, so that the program is done sooner. */
            uint32_t p=1,c=0;for(uint32_t j=0;j<rounds;j++){c=c*KERNEL_A+KERNEL_C;p*=KERNEL_A;}
            for(uint32_t i=0;i<n;i++)expected[i]=expected[i]*p+c;
        }
        TRY(copy(AIOS_TRANSFER_TO_DEVICE,in,x,n*4ull,&e));if(!wait_for(&e,1,10*SECOND))stop("a copy",0);
        TRY(aios_queue_describe(devices,queue,&qi));q=qi.native;TRY(aios_allocation_native(devices,x,&m));
        aios_allocation_use use={x,AIOS_ACCESS_READ|AIOS_ACCESS_WRITE,0};
        aios_operation_spec s={.queue=queue,.kind=AIOS_OPERATION_COMPUTE,.uses=&use,.use_count=1,.done=ended,.user=&e};
        t=now();TRY(aios_operation_begin(devices,&s,&o));
        TRY(k->submit(kernel,q,m,n,rounds,&f));TRY(aios_operation_submitted(devices,o,&f,1));
        if(!wait_for(&e,2,60*SECOND))stop("a computation",0);
        whole[r]=atomic_load(&e.over)-t;inside[r]=k->device_ns(kernel);
        TRY(copy(AIOS_TRANSFER_FROM_DEVICE,x,in,n*4ull,&e));if(!wait_for(&e,3,10*SECOND))stop("a copy",0);
        same=!atomic_load(&e.bad) && !memcmp(a,expected,n*4ull);
    }
    check("COMPUTE",same);
    (void)printf("COMPUTE_NUMBERS=%u\nCOMPUTE_ROUNDS=%u\n",n,rounds);
    if(same) {
        percentiles("COMPUTE_SUBMISSION_TO_END_NS",whole,20);
        if(inside[0])percentiles("COMPUTE_BY_THE_DEVICE_NS",inside,20);else (void)printf("COMPUTE_BY_THE_DEVICE_NS=NOT_REPORTED\n");
        (void)printf("COMPUTE_BY_ONE_PROCESSOR_THREAD_NS=%" PRIu64 "\n",cpu);
    }
    free(expected);give(in);give(x);k->close(kernel);
}
static void contraction(uint64_t budget) {
    aios_allocation a=take(memory,budget/4),b=take(memory,budget/4);static uint64_t down[20],up[20];int ok=1;
    aios_device_limits none=limits;none.operations=0;none.warning_operations=0;none.memory_bytes=0;
    for(int r=0;r<20 && ok;r++) {
        ends e={0},more={0};aios_device_status s;uint32_t before=0;
        for(;before<8;before++)if(copy(AIOS_TRANSFER_WITHIN,a,b,budget/4,&e)!=AIOS_OK)break;
        uint64_t t=now();TRY(aios_device_set_limits(devices,device,&none));
        do {(void)aios_devices_observe(devices);TRY(aios_device_get_status(devices,device,&s));} while(s.entitlement.operations && now()<t+5*SECOND);
        down[r]=now()-t;
        /* What was begun ends; nothing else begins; memory stays whose it was. */
        ok=before && copy(AIOS_TRANSFER_WITHIN,a,b,4096,&more)!=AIOS_OK && wait_for(&e,before,60*SECOND) && !atomic_load(&e.bad);
        aios_domain_status d;TRY(aios_domain_get_status(devices,memory,&d));ok=ok && d.committed_bytes==budget/2;
        t=now();TRY(aios_device_set_limits(devices,device,&limits));
        do {(void)aios_devices_observe(devices);TRY(aios_device_get_status(devices,device,&s));} while(!s.live && now()<t+5*SECOND);
        up[r]=now()-t;ok=ok && s.live && copy(AIOS_TRANSFER_WITHIN,a,b,4096,&more)==AIOS_OK && wait_for(&more,1,10*SECOND);
    }
    if(check("CONTRACTION_AND_RECOVERY",ok)){percentiles("CONTRACTION_NS",down,20);percentiles("RECOVERY_NS",up,20);}
    give(a);give(b);
}

static uint64_t bytes_of(const char *t) {
    char *end;const unsigned long long n=strtoull(t,&end,10);
    const unsigned shift=*end=='K'?10:*end=='M'?20:*end=='G'?30:0;
    return end==t || (shift?end[1]:*end)?0:(uint64_t)n<<shift;
}
static int usage(void) {
    (void)fprintf(stderr,"usage: aios-device-qualify --backend NAME [--options TEXT] [--device N] [--memory 16M] [--rounds 256]\n");
    return 2;
}
static const char *const classes[]={"UNKNOWN","CPU","DISCRETE","INTEGRATED","SOFTWARE","SIMULATED"};
#ifdef QUALIFY_ONE_BACKEND                 /* linked to one adapter, as on macOS */
extern const aios_backend_library aios_backend_library_1;
#endif
int main(int argc,char **argv) {
    const char *backend=NULL,*options=NULL;uint64_t budget=16*MIB;uint32_t index=0,rounds=256;
#ifdef QUALIFY_ONE_BACKEND
    backend=aios_backend_library_1.name;
#endif
    for(int i=1;i<argc;i+=2) {
        if(i+1==argc)return usage();
        const char *v=argv[i+1];
        if(!strcmp(argv[i],"--backend"))backend=v;
        else if(!strcmp(argv[i],"--options"))options=v;
        else if(!strcmp(argv[i],"--device"))index=(uint32_t)strtoul(v,NULL,10);
        else if(!strcmp(argv[i],"--memory"))budget=bytes_of(v);
        else if(!strcmp(argv[i],"--rounds"))rounds=(uint32_t)strtoul(v,NULL,10);
        else return usage();
    }
    if(!backend || budget<MIB || !rounds)return usage();
    budget&=~UINT64_C(0xffff);
    char why[200]="";aios_backend table;void *adapter;int rc;uint32_t n=0;
#ifdef QUALIFY_ONE_BACKEND
    const aios_backend_loaded *const loaded=NULL;
    rc=aios_backend_library_1.open(options,&adapter,&table,why,sizeof(why));
#else
    aios_backend_loaded *loaded;
    rc=aios_backend_load(backend,options,&loaded,why,sizeof(why));
    if(rc==AIOS_OK)rc=aios_backend_get(loaded,&table,&adapter);
#endif
    if(rc==AIOS_OK && (table.count(table.context,&n)!=AIOS_OK || index>=n)){(void)snprintf(why,sizeof(why),"there is no device %u",index);rc=AIOS_REFUSED;}
    if(rc!=AIOS_OK){(void)printf("BACKEND=%s\nREASON=%s (%d)\nRESULT=NOT_TESTED\n",backend,why,rc);return rc==AIOS_REFUSED?77:1;}
    (void)setvbuf(stdout,NULL,_IOLBF,0);
    runtime_open(budget);
    aios_device_limits_defaults(&limits);limits.interval_ns=SECOND/10;limits.recovery_samples=1;limits.unmeasured=1;
    const aios_device_limits closed=limits;     /* no memory: the other devices stay untouched */
    limits.memory_bytes=budget;limits.operations=DEPTH;limits.warning_operations=DEPTH/4;
    TRY(aios_devices_attach(devices,&table,&closed,&n));
    aios_device all[65];uint32_t many;TRY(aios_devices_list(devices,all,65,&many));device=all[many-n+index];
    TRY(aios_device_describe(devices,device,&info));TRY(aios_device_set_limits(devices,device,&limits));
    TRY(aios_device_domain(devices,device,0,&memory));near=memory;
    together=info.domain[0].host_access==AIOS_SUPPORT_YES;
    if(!together)for(uint32_t i=1;i<info.domains;i++)if(info.domain[i].host_access==AIOS_SUPPORT_YES)TRY(aios_device_domain(devices,device,i,&near));
    (void)printf("BACKEND=%s\nDEVICE=%s\nDEVICE_CLASS=%s\nMEMORY_BUDGET_BYTES=%" PRIu64 "\nUNIFIED_MEMORY=%s\n",table.name,info.name,
        classes[info.device_class<6?info.device_class:0],budget,info.unified==AIOS_SUPPORT_YES?"yes":info.unified==AIOS_SUPPORT_NO?"no":"not said");
    const int imitation=!strncmp(info.name,"Mock",4) || info.device_class==AIOS_DEVICE_SIMULATED;
    (void)printf("EVIDENCE=%s\n",imitation?"IMITATION":info.device_class==AIOS_DEVICE_VIRTUAL?"SOFTWARE_DRIVER":"PHYSICAL_DEVICE");
    if(!together && !near.generation)stop("no memory that the host reaches",0);
    uint32_t engine=0;while(engine<info.engines && !(info.engine[engine].kinds&AIOS_QUEUE_COMPUTE))engine++;
    if(engine==info.engines)engine=0;

    pthread_t control;aios_device_status s;atomic_store(&governing,1);
    if(pthread_create(&control,NULL,govern,NULL)!=0)stop("a thread",0);
    const uint64_t start=now();
    host=all[0];int ready;
    do {nap(SECOND/20);TRY(aios_device_get_status(devices,device,&s));ready=host_has();} while((!s.live || !ready) && now()<start+30*SECOND);
    check("HOST_ENTITLED",ready);
    if(!check("DEVICE_ENTITLED",s.live) || !ready)stop("the entitlement",(int)s.reason);
    aios_queue_spec q={device,engine,DEPTH,AIOS_QUEUE_ORDERED,0};TRY(aios_queue_create(devices,&q,&queue));

    static const device_kernel *const kernels[]={
#ifdef QUALIFY_VULKAN
        &kernel_vulkan,
#endif
#ifdef QUALIFY_CUDA
        &kernel_cuda,
#endif
#ifdef QUALIFY_METAL
        &kernel_metal,
#endif
        NULL};
    const device_kernel *k=NULL;for(size_t i=0;kernels[i];i++)if(!strcmp(kernels[i]->backend,table.name))k=kernels[i];
    budget_is_kept(budget);copies(budget);small_ones();compute(k,loaded,adapter,index,engine,budget,rounds);contraction(budget);
    (void)printf("DEVICE_LOSS=NOT_TESTED\n");                                      /* never provoked on somebody's computer */

    aios_devices_stats t;TRY(aios_devices_get_stats(devices,&t));
    (void)printf("OPERATIONS=%" PRIu64 "\nCOMPLETED=%" PRIu64 "\nFAILED=%" PRIu64 "\nLOST=%" PRIu64 "\nDUPLICATES=%" PRIu64 "\n",
        t.submitted,t.completed,t.failed,t.lost,t.duplicates);
    (void)printf("HOST_WITHOUT_BUDGET=%u\n",host_without);
    check("OPERATION_CONSERVATION",t.begun==t.withdrawn+t.submitted && t.submitted==t.completed+t.failed+t.lost && !t.failed && !t.lost && !t.duplicates);
    check("MEMORY_CONSERVATION",t.allocated==t.freed && !t.allocations && t.handles_given==t.handles_released);
    atomic_store(&governing,0);(void)pthread_join(control,NULL);
    TRY(aios_queue_destroy(devices,queue));
    check("DETACHED",aios_devices_detach(devices,table.name)==AIOS_OK);
#ifdef QUALIFY_ONE_BACKEND
    rc=aios_backend_library_1.close(adapter);
#else
    rc=aios_backend_unload(loaded);
#endif
    check("ADAPTER_CLOSED",rc==AIOS_OK);
    TRY(aios_devices_destroy(devices));TRY(aios_host_sampler_destroy(sampler));TRY(aios_fms_destroy(fms));
    TRY(aios_ledger_destroy(ledger));TRY(aios_registry_destroy(registry));TRY(aios_authority_close(authority));TRY(aios_authority_destroy(authority));
    (void)printf("RESULT=%s\n",failures?"FAIL":"PASS");
    return failures!=0;
}
