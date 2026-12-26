#include "device_rig.h"
#include "aios_test.h"
#include <string.h>

const aios_device_limits RIG_LIMITS={.memory_bytes=64*MIB,.reserve_bytes=MIB,.max_sample_age_ns=1000000,
    .operations=16,.warning_operations=4,.recovery_samples=2};
void rig_describe(uint32_t which,aios_simulated_device *out) {
    memset(out,0,sizeof(*out));
    aios_device_info *i=&out->info;
    static const char *const names[]={"First","Second","Unified","Loner"};
    memcpy(i->name,names[which],strlen(names[which]));
    for(int k=0;k<16;k++)i->identity[k]=(uint8_t)(which*16+k+1);
    i->known=AIOS_KNOWN_IDENTITY|AIOS_KNOWN_VENDOR;i->vendor_id=0x1a10;i->product_id=which+1;
    i->device_class=AIOS_DEVICE_SIMULATED;
    i->unified=which==RIG_UNIFIED?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO;
    i->peer_transfers=which<RIG_UNIFIED?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO;
    i->cancellation=AIOS_SUPPORT_YES;i->synchronization=AIOS_SYNC_QUERY;
    i->engines=2;
    i->engine[0]=(aios_engine_info){AIOS_QUEUE_COMPUTE|AIOS_QUEUE_TRANSFER,0};
    i->engine[1]=(aios_engine_info){AIOS_QUEUE_TRANSFER,2};
    i->domains=which==RIG_UNIFIED?1:2;
    i->domain[0]=(aios_domain_info){.kind=which==RIG_UNIFIED?AIOS_DOMAIN_UNIFIED:AIOS_DOMAIN_DEVICE,
        .known=AIOS_KNOWN_TOTAL|AIOS_KNOWN_ALIGNMENT,.total_bytes=which==RIG_DISCRETE?64*MIB:32*MIB,.alignment=256,
        .host_access=which==RIG_UNIFIED?AIOS_SUPPORT_YES:AIOS_SUPPORT_NO};
    if(which!=RIG_UNIFIED)
        i->domain[1]=(aios_domain_info){.kind=AIOS_DOMAIN_PINNED,.known=AIOS_KNOWN_TOTAL,.total_bytes=16*MIB,
            .host_access=AIOS_SUPPORT_YES};
    out->operation_ns=1000;out->unordered=which!=RIG_LONER;
}
void rig_pass(uint64_t ns){atomic_fetch_add(&rig_clock,ns);}
void rig_devices_observe(devices_rig *r) {
    if(!atomic_load(&rig_live_clock))rig_pass(1);
    MUST(aios_devices_observe(r->d)==AIOS_OK);
}
void rig_devices_open(devices_rig *r,const devices_rig_config *c) {
    memset(r,0,sizeof(*r));
    if(c->no_pool)rig_open_base(&r->g,&c->base);else rig_open(&r->g,&c->base);
    r->count=c->devices;
    /* A device that uses the memory of the host is judged by its pressure as well. */
    if(!c->closed)rig_capacity(&r->g,c->base.lanes);
    aios_simulated_device is[RIG_DEVICES];
    for(uint32_t i=0;i<r->count;i++)rig_describe(i,&is[i]);
    aios_simulation_config s={.name="simulated",.device=is,.devices=r->count,.allocations=4096,.queues=64,
        .operations=4096,.offers=c->offers,.threads=c->threads?&r->g.ops:NULL};
    if(r->count) {
        CHECK(aios_simulation_create(&r->g.platform,&s,&r->sim)==AIOS_OK);
        CHECK(aios_simulation_backend(r->sim,&r->backend)==AIOS_OK);
    }
    aios_devices_config t=c->table;
    if(!t.devices)aios_devices_defaults(&t);
    CHECK(aios_devices_create(c->threads?&r->g.ops:NULL,&t,r->g.fms,&r->d)==AIOS_OK);
    if(!r->count)return;
    uint32_t n=0;
    aios_device all[RIG_DEVICES+1];
    aios_device_limits limits=RIG_LIMITS;
    if(c->age_ns)limits.max_sample_age_ns=c->age_ns;
    CHECK(aios_devices_attach(r->d,&r->backend,&limits,&n)==AIOS_OK && n==r->count);
    CHECK(aios_devices_list(r->d,all,RIG_DEVICES+1,&n)==AIOS_OK && n==r->count+1);
    for(uint32_t i=0;i<r->count;i++) {
        r->device[i]=all[i+1];
        CHECK(aios_device_domain(r->d,r->device[i],0,&r->memory[i])==AIOS_OK);
        if(i!=RIG_UNIFIED)CHECK(aios_device_domain(r->d,r->device[i],1,&r->pinned[i])==AIOS_OK);
        if(c->no_queues)continue;
        aios_queue_spec q={r->device[i],0,c->queue_capacity?c->queue_capacity:8,i==RIG_LONER?AIOS_QUEUE_ORDERED:0,0};
        CHECK(aios_queue_create(r->d,&q,&r->queue[i])==AIOS_OK);
    }
    if(!c->closed)rig_devices_observe(r);
    for(uint32_t i=0;i<r->count && !c->closed;i++)CHECK(rig_device(r,i).entitlement.operations==16);
}
void rig_condition(devices_rig *r,uint32_t device,uint32_t state,uint32_t pressure) {
    aios_simulated_condition c;
    MUST(aios_simulation_get_condition(r->sim,device,&c)==AIOS_OK);
    c.state=state;c.pressure=pressure;
    MUST(aios_simulation_set_condition(r->sim,device,&c)==AIOS_OK);
}
aios_device_status rig_device(devices_rig *r,uint32_t device) {
    aios_device_status s;
    MUST(aios_device_get_status(r->d,r->device[device],&s)==AIOS_OK);
    return s;
}
aios_domain_status rig_domain(devices_rig *r,aios_domain which) {
    aios_domain_status s;
    MUST(aios_domain_get_status(r->d,which,&s)==AIOS_OK);
    MUST(s.committed_bytes==s.shared_bytes+s.private_bytes+s.scratch_bytes);
    MUST(s.reclaimable_bytes<=s.scratch_bytes && s.in_flight_bytes<=s.committed_bytes+s.registered_bytes);
    MUST(s.committed_bytes+s.reserved_bytes<=s.peak_bytes);
    return s;
}
aios_simulation_stats rig_simulation(devices_rig *r) {
    aios_simulation_stats s;
    MUST(aios_simulation_get_stats(r->sim,&s)==AIOS_OK);
    MUST(!s.premature && !s.violations);
    MUST(s.submitted==s.completed+s.failed+s.dropped+s.lost+s.outstanding);
    MUST(s.allocated==s.freed+s.allocations && s.queues_created==s.queues_destroyed+s.queues);
    return s;
}
aios_devices_stats rig_devices(devices_rig *r) {
    aios_devices_stats s;
    MUST(aios_devices_get_stats(r->d,&s)==AIOS_OK);
    MUST(s.begun==s.withdrawn+s.submitted+s.submitting);
    MUST(s.submitted==s.completed+s.failed+s.lost+s.outstanding);
    MUST(s.allocated+s.adopted==s.freed+s.returned+s.allocations);
    MUST(s.handles_given==s.handles_released+s.handles);
    MUST(s.fences_created==s.fences_released+s.fences && s.queues_created==s.queues_destroyed+s.queues);
    return s;
}
uint32_t rig_step(devices_rig *r) {
    uint32_t n=0;
    MUST(aios_devices_step(r->d,&n)==AIOS_OK);
    return n;
}
aios_allocation rig_allocate(devices_rig *r,aios_domain domain,uint64_t bytes,uint32_t purpose,const aios_drone *owner) {
    aios_allocation a;
    aios_allocation_spec s={.domain=domain,.bytes=bytes,.purpose=purpose};
    if(owner)s.owner=*owner;
    MUST(aios_allocation_create(r->d,&s,&a)==AIOS_OK);
    return a;
}
void rig_release(devices_rig *r,aios_allocation a,const aios_drone *owner) {
    MUST(aios_allocation_release(r->d,owner,a)==AIOS_OK);
}
aios_operation rig_work(devices_rig *r,uint32_t device,uint64_t duration,const aios_operation_spec *spec) {
    aios_operation_spec s;memset(&s,0,sizeof(s));
    if(spec)s=*spec;
    s.queue=r->queue[device];
    if(!s.kind)s.kind=AIOS_OPERATION_COMPUTE;
    aios_operation o;aios_queue_info q;aios_native fence;
    aios_native use[AIOS_OPERATION_USES];
    MUST(aios_operation_begin(r->d,&s,&o)==AIOS_OK);
    MUST(aios_queue_describe(r->d,s.queue,&q)==AIOS_OK);
    for(uint32_t i=0;i<s.use_count;i++)MUST(aios_allocation_native(r->d,s.uses[i].allocation,&use[i])==AIOS_OK);
    aios_simulated_work w={.duration_ns=duration,.uses=use,.use_count=s.use_count};
    MUST(aios_simulation_submit(r->sim,q.native,&w,&fence)==AIOS_OK);
    MUST(aios_operation_submitted(r->d,o,&fence,1)==AIOS_OK);
    return o;
}
void rig_devices_shut(devices_rig *r) {
    for(uint32_t i=0;i<r->count;i++)if(r->queue[i].generation)CHECK(aios_queue_destroy(r->d,r->queue[i])==AIOS_OK);
    aios_devices_stats s=rig_devices(r);
    CHECK(!s.outstanding && !s.submitting && !s.waiting && !s.granted);
    CHECK(!s.allocations && !s.handles && !s.fences && !s.queues);
    CHECK(aios_devices_destroy(r->d)==AIOS_OK);
    if(r->sim) {
        aios_simulation_stats t=rig_simulation(r);
        CHECK(!t.outstanding && !t.allocations && !t.fences && !t.queues && !t.bytes && !t.premature && !t.violations);
        CHECK(aios_simulation_destroy(r->sim)==AIOS_OK);
    }
    if(r->g.pool){rig_finish(&r->g);rig_shut(&r->g);}else rig_shut_base(&r->g);
}
