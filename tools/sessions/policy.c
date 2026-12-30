#define _GNU_SOURCE
#include "policy.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#define MIB (UINT64_C(1)<<20)
static uint64_t between(uint64_t v,uint64_t least,uint64_t most){return v<least?least:v>most?most:v;}
int keeper_policy_for(uint64_t usable,uint64_t graphics,keeper_policy *p) {
    aios_breakers_config b;memset(p,0,sizeof(*p));
    int rc=aios_breakers_defaults(&b,sizeof(b),usable,graphics);if(rc!=AIOS_OK)return rc;
    p->usable_bytes=usable;p->graphics_bytes=graphics;
    p->emergency_bytes=b.limit[AIOS_BREAKER_EMERGENCY].trip_bytes;
    /* 3.5 GiB for each engine, because a machine sold with 4 GiB has less than that to use. */
    p->engines=(uint32_t)between((usable-graphics)/(3584*MIB),1,8);
    p->engine_bytes=between(usable/16,256*MIB,1024*MIB)&~(MIB-1);
    p->store_bytes=between(usable/64,32*MIB,256*MIB)&~(MIB-1);
    p->text_bytes=256*1024;
    p->sessions=usable<6144*MIB?512:1024;
    p->limit_bytes=p->engines*p->engine_bytes+p->store_bytes+64*MIB;
    return AIOS_OK;
}
/* A graphics device that has no memory of its own, as far as its driver tells. */
static int shares_memory(void) {
    DIR *d=opendir("/sys/class/drm");int found=0;
    if(!d)return 0;
    for(struct dirent *e;(e=readdir(d));) {
        char path[320];unsigned n;char rest;
        if(sscanf(e->d_name,"card%u%c",&n,&rest)!=1)continue;
        (void)snprintf(path,sizeof(path),"/sys/class/drm/%s/device/mem_info_vram_total",e->d_name);
        if(access(path,F_OK)!=0)found=1;
    }
    closedir(d);return found;
}
int keeper_policy_here(const aios_platform *platform,keeper_policy *p) {
    aios_physical m;uint64_t usable=0,graphics=0;
    int rc=aios_host_physical(platform,NULL,&m);if(rc!=AIOS_OK)return rc;
    if(!aios_physical_get(&m,AIOS_PHYSICAL_USABLE,&usable))return AIOS_REFUSED;
    (void)aios_physical_get(&m,AIOS_PHYSICAL_GPU_SHARED,&graphics);
    if(!graphics && shares_memory())graphics=between(usable/16,0,512*MIB);
    if(graphics>usable/4)graphics=usable/4;
    return keeper_policy_for(usable,graphics,p);
}
void keeper_policy_apply(const keeper_policy *p,aios_setup *s) {
    aios_profile *q=&s->profile;
    q->lanes=2;q->contexts=p->engines+6;                       /* the engines, and peers that only look */
    q->queue_capacity=16;q->deferrable_capacity=16;q->async_capacity=16;q->resources=1;q->references=1;q->ports=1;
    q->arena_bytes=2*MIB;q->scratch_bytes=4096;q->context_bytes=64*1024;
    q->memory_cap_bytes=p->limit_bytes;q->host_reserve_bytes=p->emergency_bytes;
    q->sample_interval_ns=UINT64_C(500000000);q->sample_validity_ns=UINT64_C(2000000000);
    q->reserved_cores=0;q->cores_per_lane=0.1;q->diagnostics=1;
    s->memory.breakers=1;s->memory.lanes_kept=1;              /* a compiler at work is no reason to open no page */
    s->memory.usable_bytes=p->usable_bytes;s->memory.gpu_shared_bytes=p->graphics_bytes;
    s->sessions.sessions=p->sessions;s->sessions.links=4*p->sessions;s->sessions.descriptors=p->sessions/2;
    s->sessions.descriptor_bytes=2048;s->sessions.store_bytes=p->store_bytes;s->sessions.object_bytes=p->text_bytes+64*1024;
}
