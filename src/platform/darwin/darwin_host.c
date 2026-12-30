/* Darwin collector: Mach VM and CPU statistics, and the kernel's VM pressure
 * level. No resource groups. */
#include "aios/host.h"
#include "darwin_normalize.h"
#include "../common/host_math.h"
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <time.h>

struct aios_host_sampler {
    aios_platform platform;
    uint64_t validity_ns,min_window_ns;
    uint32_t flags;
    mach_port_t host;
    int primed;
    uint64_t at_ns,self_ns;
    aios_darwin_ticks ticks;
};

/* Darwin's CLOCK_MONOTONIC already advances during sleep. */
int aios_host_platform(aios_platform *out) {return aios_posix_platform(out);}

int aios_host_sampler_create(const aios_platform *p,const aios_host_config *c,
                             aios_host_sampler **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!p || !p->monotonic_ns || !c || !c->validity_ns || !c->min_window_ns)return AIOS_INVALID;
    aios_host_sampler *s=calloc(1,sizeof(*s));
    if(!s)return AIOS_NOMEM;
    s->platform=*p;s->validity_ns=c->validity_ns;s->min_window_ns=c->min_window_ns;
    s->flags=c->flags;
    s->host=mach_host_self();      /* one port reference, released on destroy */
    *out=s;return AIOS_OK;
}

static int read_memory(const aios_host_sampler *s,uint64_t *bytes) {
    vm_statistics64_data_t vm;
    mach_msg_type_number_t count=HOST_VM_INFO64_COUNT;
    vm_size_t page=0;
    if(host_statistics64(s->host,HOST_VM_INFO64,(host_info64_t)&vm,&count)!=KERN_SUCCESS ||
       host_page_size(s->host,&page)!=KERN_SUCCESS || !page)return -1;
    *bytes=aios_darwin_available_bytes(vm.free_count,vm.inactive_count,
                                       vm.external_page_count,(uint64_t)page);
    return 0;
}
static int read_cpu(const aios_host_sampler *s,aios_darwin_ticks *t,uint32_t *cpus) {
    host_cpu_load_info_data_t load;
    mach_msg_type_number_t count=HOST_CPU_LOAD_INFO_COUNT;
    int active=0;size_t size=sizeof(active);
    if(host_statistics(s->host,HOST_CPU_LOAD_INFO,(host_info_t)&load,&count)!=KERN_SUCCESS ||
       sysctlbyname("hw.activecpu",&active,&size,NULL,0)!=0 || active<=0)return -1;
    t->user=load.cpu_ticks[CPU_STATE_USER];t->system=load.cpu_ticks[CPU_STATE_SYSTEM];
    t->idle=load.cpu_ticks[CPU_STATE_IDLE];t->nice=load.cpu_ticks[CPU_STATE_NICE];
    *cpus=(uint32_t)active;
    return 0;
}

int aios_host_sampler_sample(aios_host_sampler *s,aios_resource_sample *out,
                             uint32_t *signals) {
    if(out)memset(out,0,sizeof(*out));
    if(signals)*signals=0;
    if(!s || !out)return AIOS_INVALID;
    uint64_t now;
    if(s->platform.monotonic_ns(s->platform.context,&now)!=0 || !now)return AIOS_INTERNAL;
    if(s->primed && now>=s->at_ns && now-s->at_ns<s->min_window_ns)return AIOS_BUSY;

    uint32_t seen=0;
    aios_resource_sample r;memset(&r,0,sizeof(r));
    r.timestamp_ns=now;r.valid_until_ns=aios_host_sat_add(now,s->validity_ns);
    r.quality=AIOS_SAMPLE_INVALID;

    /* The pressure level is a standard facility here, so failing to read it is
       an anomaly and fails closed. */
    int level=0;size_t size=sizeof(level);
    r.pressure=AIOS_PRESSURE_UNKNOWN;
    if(sysctlbyname("kern.memorystatus_vm_pressure_level",&level,&size,NULL,0)==0){
        r.pressure=aios_darwin_pressure(level);seen|=AIOS_HOST_SIGNAL_PRESSURE;
    }

    int memory_ok=read_memory(s,&r.available_bytes)==0;
    if(memory_ok)seen|=AIOS_HOST_SIGNAL_MEMORY;

    aios_darwin_ticks ticks;uint32_t cpus=0;uint64_t self_ns=0;
    int cpu_ok=read_cpu(s,&ticks,&cpus)==0;
    if(cpu_ok && !(s->flags&AIOS_HOST_IGNORE_SELF_CPU)){
        struct timespec ts;
        if(clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&ts)!=0)cpu_ok=0;
        else self_ns=(uint64_t)ts.tv_sec*1000000000ull+(uint64_t)ts.tv_nsec;
    }
    uint64_t busy=0,total=0;
    if(cpu_ok && s->primed)aios_darwin_tick_delta(&ticks,&s->ticks,&busy,&total);
    /* The kernel rate-limits host statistics and hands frequent callers a
       cached answer. Unchanged counters are not a new measurement: say so and
       keep the baseline, unless something else must reach the FMS now. */
    if(cpu_ok && s->primed && !total && memory_ok &&
       r.pressure==AIOS_PRESSURE_NORMAL)return AIOS_BUSY;

    if(cpu_ok){
        r.capacity_cores=(double)cpus;
        if(s->primed && now>s->at_ns && total && self_ns>=s->self_ns){
            double self=(double)(self_ns-s->self_ns)/(double)(now-s->at_ns);
            r.external_busy_cores=aios_host_external_cores(
                aios_host_busy_cores(busy,total,cpus),self,cpus,(double)cpus,0.0);
            seen|=AIOS_HOST_SIGNAL_CPU;
        }
        if(!(s->primed && !total && now>s->at_ns)){
            s->primed=1;s->at_ns=now;s->ticks=ticks;s->self_ns=self_ns;
        }
    }
    if(memory_ok && cpu_ok)
        r.quality=(seen&AIOS_HOST_SIGNAL_CPU)?AIOS_SAMPLE_FRESH:AIOS_SAMPLE_PENDING;
    memcpy(out,&r,sizeof(r));
    if(signals)*signals=seen;
    return AIOS_OK;
}
int aios_host_sampler_destroy(aios_host_sampler *s) {
    if(!s)return AIOS_INVALID;
    mach_port_deallocate(mach_task_self(),s->host);
    free(s);return AIOS_OK;
}
/* Not implemented here. Periodic samples are what governs on this host. */
int aios_host_sampler_watch(aios_host_sampler *s,const aios_host_watch *w) {
    return !s || (w && !w->min_look_ns)?AIOS_INVALID:w?AIOS_REFUSED:AIOS_OK;
}
int aios_host_look(void *source,uint64_t *next){(void)source;(void)next;return AIOS_REFUSED;}
int aios_host_notifier_create(const aios_host_notifier_config *c,aios_host_notifier **out) {
    if(out)*out=NULL;
    return c && out?AIOS_REFUSED:AIOS_INVALID;
}
int aios_host_notifier_status(aios_host_notifier *n,uint64_t *notices) {
    (void)n;
    if(notices)*notices=0;
    return AIOS_INVALID;
}
int aios_host_notifier_destroy(aios_host_notifier *n){(void)n;return AIOS_INVALID;}

/* Who occupies memory (aios/physical.h) is not collected here yet; the samples and the FMS do
   without. A program can report the figures it has itself. */
int aios_host_physical(const aios_platform *platform,const aios_host_physical_config *c,aios_physical *out) {
    if(!platform || !out || (c && (c->size!=sizeof(*c) || (c->flags&~AIOS_HOST_PHYSICAL_QUICK))))return AIOS_INVALID;
    aios_physical_init(out);
    return AIOS_REFUSED;
}
int aios_host_process_started(int64_t pid,uint64_t *started) {
    if(started)*started=0;
    return pid<=0 || !started?AIOS_INVALID:AIOS_REFUSED;
}
int aios_host_process_memory(int64_t pid,uint64_t *proportional,uint64_t *private_bytes) {
    if(proportional)*proportional=0;
    if(private_bytes)*private_bytes=0;
    return pid<=0 || !proportional || !private_bytes?AIOS_INVALID:AIOS_REFUSED;
}
