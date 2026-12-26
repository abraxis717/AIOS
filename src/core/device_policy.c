/* The FMS side of devices: one publication per device, by the rules of the host's.
 * Fresh evidence or nothing; less at once; more only after several good samples. */
#include "device_layer.h"

static uint64_t sat_add(uint64_t a,uint64_t b){return a>UINT64_MAX-b?UINT64_MAX:a+b;}
static uint64_t sat_sub(uint64_t a,uint64_t b){return a>b?a-b:0;}
static uint64_t least(uint64_t a,uint64_t b){return a<b?a:b;}

static int unified(const aios_dev *v) {
    if(v->info.unified==AIOS_SUPPORT_YES)return 1;
    for(uint32_t k=0;k<v->info.domains;k++)if(v->info.domain[k].kind==AIOS_DOMAIN_UNIFIED)return 1;
    return 0;
}
static uint32_t classify(const aios_dev *v,const aios_device_sample *s) {
    uint32_t p=s->pressure;
    for(uint32_t k=0;k<v->info.domains;k++) {
        /* What a device takes from the system is judged with the system. */
        if(v->info.domain[k].kind!=AIOS_DOMAIN_DEVICE || !(s->available_known>>k&1))continue;
        if(v->limits.critical_available_bytes && s->available_bytes[k]<v->limits.critical_available_bytes)
            return AIOS_PRESSURE_CRITICAL;
        if(v->limits.warning_available_bytes && s->available_bytes[k]<v->limits.warning_available_bytes &&
           p!=AIOS_PRESSURE_CRITICAL)p=AIOS_PRESSURE_WARNING;
    }
    return p;
}
/* A device without a memory of its own shares the pressure on that of the host. */
static void ask_host(aios_devices *d,uint32_t *pressure,uint64_t *missing) {
    aios_fms_status f;aios_fms_demand want;
    if(aios_fms_get_status(d->fms,&f)!=AIOS_OK || aios_fms_get_demand(d->fms,&want)!=AIOS_OK)return;
    if(f.pressure==AIOS_PRESSURE_CRITICAL)*pressure=AIOS_PRESSURE_CRITICAL;
    else if(f.pressure==AIOS_PRESSURE_WARNING && *pressure!=AIOS_PRESSURE_CRITICAL)*pressure=AIOS_PRESSURE_WARNING;
    if(f.pressure==AIOS_PRESSURE_WARNING || f.pressure==AIOS_PRESSURE_CRITICAL)*missing=want.reclaim_bytes;
}
/* Why this sample grants nothing, or AIOS_FMS_GRANTED. */
static uint32_t judge(const aios_dev *v,const aios_device_sample *s,uint64_t now,uint64_t *until) {
    if(!s)return AIOS_FMS_NO_SAMPLE;
    if(!s->timestamp_ns || s->timestamp_ns>now || s->valid_until_ns<=s->timestamp_ns ||
       s->state==AIOS_DEVICE_STATE_UNKNOWN || s->state>AIOS_DEVICE_GONE ||
       (s->pressure!=AIOS_PRESSURE_UNKNOWN && s->pressure!=AIOS_PRESSURE_NORMAL &&
        s->pressure!=AIOS_PRESSURE_WARNING && s->pressure!=AIOS_PRESSURE_CRITICAL))return AIOS_FMS_UNTRUSTED_SAMPLE;
    if(s->timestamp_ns<=v->newest)return AIOS_FMS_REPLAYED_SAMPLE;
    *until=least(s->valid_until_ns,sat_add(s->timestamp_ns,v->limits.max_sample_age_ns));
    if(*until<=now)return AIOS_FMS_EXPIRED_SAMPLE;
    if(s->state!=AIOS_DEVICE_AVAILABLE || s->health==AIOS_HEALTH_FAILED)return AIOS_FMS_UNAVAILABLE;
    return AIOS_FMS_GRANTED;
}
void aios_devices_tick(aios_devices *d,uint32_t i,const aios_device_sample *s,uint64_t now,const uint64_t *base) {
    aios_dev *v=DEVICE(d,i);
    const aios_device_entitlement old=v->entitlement;
    uint64_t until=0,missing=0;
    /* A reset is told by the epoch: the device answers, but nothing of ours is on it. */
    if(s && v->state!=AIOS_DEVICE_GONE && (s->state==AIOS_DEVICE_GONE || (v->epoch && s->epoch && s->epoch!=v->epoch))) {
        v->sample=*s;
        aios_devices_lose(d,i);                /* comes back here without a sample */
        return;
    }
    uint32_t reason=v->state==AIOS_DEVICE_GONE?(uint32_t)AIOS_FMS_LOST:judge(v,s,now,&until);
    uint32_t pressure=AIOS_PRESSURE_UNKNOWN,allowed=0;
    int usable=reason==AIOS_FMS_GRANTED;
    if(usable) {
        pressure=classify(v,s);
        if(unified(v))ask_host(d,&pressure,&missing);
        if(pressure==AIOS_PRESSURE_CRITICAL)reason=AIOS_FMS_PRESSURE;
        else if(pressure==AIOS_PRESSURE_WARNING) {
            allowed=v->limits.warning_operations && v->level;       /* goes on, never starts */
            reason=allowed?AIOS_FMS_CONTRACTED:AIOS_FMS_PRESSURE;
        } else allowed=2;
        if(allowed && !v->limits.operations && !v->limits.memory_bytes){allowed=0;reason=AIOS_FMS_NO_HEADROOM;}
        /* Evidence with a gap in it does not add up. */
        if(old.generation && s->timestamp_ns>=old.expires_ns && (v->level || v->good)) {
            if(v->level)v->count.contractions++;
            v->level=v->good=0;
            if(allowed==1){allowed=0;reason=AIOS_FMS_PRESSURE;}
        }
        if(v->epoch==0)v->epoch=s->epoch;
        v->newest=s->timestamp_ns;v->sample=*s;v->state=s->state;v->health=s->health;
    } else if(s && (reason==AIOS_FMS_UNAVAILABLE)) {
        v->newest=s->timestamp_ns;v->sample=*s;v->state=s->state;v->health=s->health;
    }
    if(allowed==2 && v->level<2) {
        uint32_t need=v->limits.recovery_samples?v->limits.recovery_samples:1;
        if(++v->good>=need){v->level=2;if(v->count.contractions)v->count.recoveries++;}
        else reason=AIOS_FMS_RECOVERING;
    } else if(allowed<2) {
        if(v->level>allowed)v->count.contractions++;
        v->level=allowed;v->good=0;
    }

    aios_device_entitlement e;memset(&e,0,sizeof(e));
    e.generation=old.generation+1;e.published_ns=now>old.published_ns?now:old.published_ns;
    /* While it is recovering nothing is granted, but the evidence counts until then. */
    e.expires_ns=usable && (v->level || v->good)?until:e.published_ns+1;
    e.operations=v->level==2?v->limits.operations:v->level?v->limits.warning_operations:0;
    e.permitted=e.operations!=0;e.drain=!v->level;
    if(v->level)e.transfer_bytes=v->limits.transfer_bytes?v->limits.transfer_bytes:UINT64_MAX;
    v->shortfall=0;
    for(uint32_t k=0;k<v->info.domains;k++) {
        aios_dom *m=DOMAIN(d,v->domain[k]);
        uint64_t held=sat_add(m->now.committed_bytes,m->now.reserved_bytes),budget=0;
        uint64_t seen=base?base[k]:least(v->low[0][k],v->low[1][k]);
        int measured=usable && (s->available_known>>k&1);
        v->low[1][k]=v->low[0][k];v->low[0][k]=m->now.committed_bytes;
        if(usable) {
            m->now.known=measured?AIOS_KNOWN_AVAILABLE:0;
            m->now.available_bytes=measured?s->available_bytes[k]:0;
        }
        if(measured && !m->coupled)
            budget=sat_add(least(seen,m->now.committed_bytes),sat_sub(s->available_bytes[k],v->limits.reserve_bytes));
        /* The ledger of the host has the last word on what is coupled with it. */
        else if(m->coupled || v->limits.unmeasured)budget=UINT64_MAX;
        budget=least(budget,v->limits.memory_bytes);
        if(v->level==1)budget=least(budget,held);          /* goes on, does not grow */
        e.memory_bytes[k]=v->level?budget:0;
        if(!usable)continue;
        /* What would have to go, whatever is granted: beyond the limit, or missing to a floor. */
        uint64_t over=sat_sub(held,v->limits.memory_bytes);
        if(measured && !m->coupled) {
            uint64_t floor=v->limits.warning_available_bytes>v->limits.reserve_bytes?
                v->limits.warning_available_bytes:v->limits.reserve_bytes;
            uint64_t low=sat_sub(floor,s->available_bytes[k]);
            if(low>over)over=low;
        } else if(m->coupled && m->info.kind==AIOS_DOMAIN_UNIFIED && missing>over)over=missing;
        v->shortfall=sat_add(v->shortfall,least(over,held));
    }
    v->entitlement=e;v->reason=reason;v->pressure=pressure;v->asked=0;
    v->count.evaluations++;
    if(v->shortfall) {
        uint64_t freed=aios_devices_reclaim(d,i,v->shortfall);
        v->shortfall=sat_sub(v->shortfall,freed);v->count.reclaimed_bytes+=freed;
    }
    if(!old.generation || old.permitted!=e.permitted || old.operations!=e.operations || old.drain!=e.drain)
        aios_devices_change(d,v);
    if(e.permitted)aios_devices_serve(d,v->body);
}
uint64_t aios_devices_budget(const aios_devices *d,const aios_dom *m,uint64_t now) {
    uint64_t budget=UINT64_MAX;int any=0;
    for(uint32_t i=0;i<d->devices.capacity;i++) {
        if(!(m->devices>>i&1))continue;
        const aios_dev *v=DEVICE(d,i);
        if(v->state==AIOS_DEVICE_GONE)continue;
        any=1;
        for(uint32_t k=0;k<v->info.domains;k++)
            if(DOMAIN(d,v->domain[k])==m)
                budget=least(budget,now<v->entitlement.expires_ns && v->level?v->entitlement.memory_bytes[k]:0);
    }
    return any?budget:0;
}
int aios_fms_tick_device(aios_devices *d,aios_device h,const aios_device_sample *s,uint64_t now,
                         aios_device_entitlement *published) {
    if(published)memset(published,0,sizeof(*published));
    if(!d || now==UINT64_MAX)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_dev *v=NULL;
    rc=aios_devices_find_device(d,h,&v);
    if(rc==AIOS_OK && v->adapter==NONE)rc=AIOS_INVALID;        /* aios_fms_tick is for the processor */
    if(rc==AIOS_OK) {
        aios_devices_tick(d,h.slot,s,now,NULL);
        if(published)*published=v->entitlement;
    }
    int by_hand=rc==AIOS_OK && !d->threaded && v->state==AIOS_DEVICE_GONE;
    rc=aios_devices_finish(d,rc);
    if(by_hand && aios_devices_step(d,NULL)==AIOS_INTERNAL)return AIOS_INTERNAL;
    return rc;
}
