/* The FMS authority: transactional policy evaluation and publication. */
#include "internal.h"
#include "aios/breaker.h"
#include "aios/fms.h"
#include <string.h>

struct aios_fms {
    aios_authority *authority;
    aios_fms_policy policy;
    aios_fms_graduated graduated;
    int graduated_on;
    uint64_t stepped_ns;               /* sample time of the latest step */
    aios_fms_demand demand;
    aios_breakers breakers;int breakers_on;
    aios_physical physical;            /* timestamp 0: none yet */
    /* What claims are measured against: memory nobody has been promised at the latest tick,
       what the ledger held then, and until when that is evidence. */
    uint64_t unpromised,held_bytes,budget,evidence_until;
};

static uint64_t sat_mul(uint64_t a,uint64_t b) {
    return b && a>UINT64_MAX/b?UINT64_MAX:a*b;
}

static uint64_t sat_add(uint64_t a,uint64_t b) {return a>UINT64_MAX-b?UINT64_MAX:a+b;}
static uint64_t sat_sub(uint64_t a,uint64_t b) {return a>b?a-b:0;}

int aios_fms_create(const aios_fms_config *config,aios_authority *a,aios_fms **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!config || !a)return AIOS_INVALID;
    aios_fms_policy policy;
    int rc=aios_fms_policy_init(&policy,config);
    if(rc!=AIOS_OK)return rc;
    aios_fms *f=AIOS_CALLOC(1,sizeof(*f));
    if(!f)return AIOS_NOMEM;
    f->authority=a;f->policy=policy;
    rc=aios_authority_lock(a);
    if(rc!=AIOS_OK){AIOS_FREE(f);return rc;}
    if(a->closing)rc=AIOS_REFUSED;
    else if(a->poisoned)rc=AIOS_INTERNAL;
    else if(a->claimed)rc=AIOS_BUSY;
    else {
        /* Fail-closed handover: nothing published before the claim survives. */
        rc=aios_authority_revoke_locked(a);
        if(rc==AIOS_OK) {
            f->policy.governor.generation=a->publication.generation;
            a->claimed=1;
            double milli=config->governor.cores_per_lane*1000;
            atomic_store(&a->lane_milli,milli<(double)UINT32_MAX?(uint32_t)milli:UINT32_MAX);
        }
    }
    int u=aios_authority_unlock(a,rc);
    if(u!=AIOS_OK){
        if(rc==AIOS_OK)a->claimed=0;
        AIOS_FREE(f);return u;
    }
    *out=f;return AIOS_OK;
}

/* Replace estimates by what the ledger holds. The governor computes
 *   ceiling = min(cap, resident + scratch + available - reserve)
 * where resident is the estimate for the drones present. Memory promised to
 * them but not yet allocated is still part of "available", so it is added to
 * the reserve, as is memory allocated so recently that the sample may not show
 * it (fresh). Memory outside the estimate is taken off the cap. */
static void account_ledger(const aios_ledger_class *h,uint64_t fresh,aios_governor_config *c,
                           aios_resource_usage *u) {
    uint64_t estimate=sat_mul(u->drones,c->state_bytes_per_drone);
    uint64_t scratch=h[AIOS_MEMORY_LANE_SCRATCH].committed+h[AIOS_MEMORY_LANE_SCRATCH].reserved;
    uint64_t other_reserved=h[AIOS_MEMORY_SHARED_IMMUTABLE].reserved+
        h[AIOS_MEMORY_RUNTIME_METADATA].reserved+h[AIOS_MEMORY_COMMUNICATION].reserved+
        h[AIOS_MEMORY_DEVICE].reserved+h[AIOS_MEMORY_COMPRESSED].reserved;
    uint64_t other=h[AIOS_MEMORY_SHARED_IMMUTABLE].committed+
        h[AIOS_MEMORY_RUNTIME_METADATA].committed+h[AIOS_MEMORY_COMMUNICATION].committed+
        h[AIOS_MEMORY_DEVICE].committed+h[AIOS_MEMORY_COMPRESSED].committed+other_reserved;
    uint64_t private_reserved=h[AIOS_MEMORY_PRIVATE_CONTEXT].reserved;
    uint64_t private_committed=h[AIOS_MEMORY_PRIVATE_CONTEXT].committed;
    uint64_t promised=sat_sub(estimate,private_committed);
    if(private_reserved>promised)promised=private_reserved;
    promised=sat_add(promised,h[AIOS_MEMORY_LANE_SCRATCH].reserved+other_reserved);
    promised=sat_add(promised,fresh);
    u->resident_bytes=estimate;
    u->scratch_bytes=scratch;
    c->host_reserve_bytes=sat_add(c->host_reserve_bytes,promised);
    c->memory_cap_bytes=sat_sub(c->memory_cap_bytes,
        other+sat_sub(private_reserved+private_committed,estimate));
}

/* Graduated WARNING. On entry *e and *next hold the strict decision. Rewrites
   them if a live grant may continue at a reduced ceiling. */
static void contract_gradually(aios_fms *f,aios_fms_policy *next,const aios_resource_sample *sample,
                               const aios_resource_usage *u,uint64_t at,aios_entitlement *e,
                               aios_fms_demand *demand,uint64_t *stepped) {
    const aios_entitlement *live=&f->authority->publication;
    int warned=next->status.reason==AIOS_FMS_PRESSURE && next->status.pressure==AIOS_PRESSURE_WARNING;
    int holding=demand->contracted && next->status.reason==AIOS_FMS_RECOVERING;
    if(!f->graduated_on || !(warned || holding) || !live->permitted || at>=live->expires_ns) {
        demand->contracted=0;demand->lane_limit=0;
        return;
    }
    if(warned) {
        int first=!demand->contracted;
        if(first)demand->lane_limit=live->lane_ceiling;
        if(first || sample->timestamp_ns-*stepped>=f->graduated.step_ns) {
            *stepped=sample->timestamp_ns;
            if(demand->lane_limit>f->graduated.floor_lanes){demand->lane_limit--;demand->steps++;}
        }
        demand->contracted=1;
    }
    /* The same arithmetic, asked what would fit if this sample were healthy. */
    aios_governor g=f->policy.governor;
    g.config=next->governor.config;
    g.recovery_count=g.config.recovery_samples-1;
    aios_resource_sample s=*sample;
    uint64_t horizon=sat_add(s.timestamp_ns,f->policy.config.max_sample_age_ns);
    if(s.valid_until_ns>horizon)s.valid_until_ns=horizon;
    s.pressure=AIOS_PRESSURE_NORMAL;
    aios_entitlement reduced;
    if(!demand->lane_limit || aios_governor_evaluate(&g,&s,u,at,&reduced)!=AIOS_OK ||
       !reduced.permitted) {
        demand->contracted=0;demand->lane_limit=0;
        return;
    }
    if(reduced.lane_ceiling>demand->lane_limit)reduced.lane_ceiling=demand->lane_limit;
    if(reduced.resident_ceiling>u->drones)reduced.resident_ceiling=u->drones;
    *e=reduced;
    next->governor.previous=reduced;
    next->status.reason=AIOS_FMS_CONTRACTED;
    next->status.contractions=f->policy.status.contractions;
}

/* No lane fits: for want of memory, or only of processors? The same policy
   answers, asked again as if there were processors enough. */
static int lacks_memory(aios_governor g,const aios_resource_sample *sample,
                        const aios_resource_usage *u,uint64_t now) {
    aios_resource_sample s=*sample;aios_entitlement e;
    s.pressure=AIOS_PRESSURE_NORMAL;s.external_busy_cores=0;
    s.capacity_cores=g.config.reserved_cores+g.config.cores_per_lane*(double)g.config.max_lanes+1;
    return aios_governor_evaluate(&g,&s,u,now,&e)!=AIOS_OK || !g.recovery_count;
}
/* Processor time that managed workloads use on lanes they hold is counted by the lane, as
   that of the pool's own threads is. The sampler, which cannot know, has it among the load of
   others. Only so much as lanes stand for is taken off, and only while it is recent. */
static double credited(const aios_authority *a,const aios_resource_sample *s,uint64_t horizon) {
    uint64_t at=atomic_load_explicit(&a->managed_at,memory_order_acquire);
    double cores=(double)atomic_load_explicit(&a->managed_milli,memory_order_relaxed)/1000;
    double most=(double)a->executing*(double)atomic_load(&a->lane_milli)/1000;
    if(!at || (s->timestamp_ns>at && s->timestamp_ns-at>horizon))return 0;
    if(cores>most)cores=most;
    return cores<s->external_busy_cores?cores:s->external_busy_cores;
}
/* The breakers with this sample and what goes with it. raised: the pressure they stand for. */
static void observe_breakers(const aios_fms *f,aios_breakers *b,const aios_resource_sample *s,
                             uint64_t promised,uint64_t at,aios_pressure *raised) {
    uint64_t value[AIOS_BREAKER_COUNT]={0};uint32_t known[AIOS_BREAKER_COUNT]={0};
    if(s && s->quality==AIOS_SAMPLE_FRESH && s->timestamp_ns && s->timestamp_ns<=at &&
       s->timestamp_ns>f->policy.governor.last_sample_timestamp_ns) {
        uint64_t headroom=sat_sub(s->available_bytes,sat_add(promised,b->config.limit[AIOS_BREAKER_EMERGENCY].trip_bytes));
        for(int i=0;i<AIOS_BREAKER_UNMANAGED;i++) {
            known[i]=1;value[i]=i==AIOS_BREAKER_ADMISSION || i==AIOS_BREAKER_RESTORATION?headroom:s->available_bytes;
        }
    }
    const aios_physical *p=&f->physical;
    if(p->timestamp_ns && at-p->timestamp_ns<f->policy.config.max_sample_age_ns) {
        known[AIOS_BREAKER_UNMANAGED]=(uint32_t)aios_physical_get(p,AIOS_PHYSICAL_UNMANAGED,&value[AIOS_BREAKER_UNMANAGED]);
        known[AIOS_BREAKER_SWAP]=p->swap_known;value[AIOS_BREAKER_SWAP]=p->disk_swaps;
    }
    aios_breakers_observe(b,value,known,at);
    if(aios_breaker_refuses(b,AIOS_BREAKER_EMERGENCY))*raised=AIOS_PRESSURE_CRITICAL;
    else if(aios_breaker_refuses(b,AIOS_BREAKER_HARD))*raised=AIOS_PRESSURE_WARNING;
}
static int no_growth(const aios_breakers *b) {
    return aios_breaker_refuses(b,AIOS_BREAKER_ADMISSION) || aios_breaker_refuses(b,AIOS_BREAKER_UNMANAGED) ||
           (b->config.enforce_swap && aios_breaker_refuses(b,AIOS_BREAKER_SWAP));
}
/* Caller holds the authority lock (and the registry lock, if bound). */
static int evaluate_and_publish(aios_fms *f,const aios_resource_sample *sample,
                                const aios_resource_usage *supplied,uint64_t now,
                                aios_entitlement *e) {
    aios_authority *a=f->authority;
    const aios_registry *r=a->registry;
    const aios_governor_config *base=&f->policy.config.governor;
    /* Judge freshness at the latest time anyone has observed. */
    uint64_t at=now>a->last_now?now:a->last_now;

    aios_resource_usage u;memset(&u,0,sizeof(u));
    if(r) {
        u.drones=r->count;u.resident_bytes=sat_mul(r->count,base->state_bytes_per_drone);
    } else u=*supplied;
    /* Scratch in use is accounted. The number of busy lanes is not passed to the
       governor, which would answer "more lanes busy than now fit" with a full
       revocation: the authority already refuses new tickets until enough lanes
       retire, so a lower ceiling is enough. */
    u.active_lanes=0;
    u.scratch_bytes=sat_mul(a->executing,base->scratch_bytes_per_lane);

    aios_fms_policy next;memcpy(&next,&f->policy,sizeof(next));
    aios_ledger_class held[AIOS_MEMORY_CLASS_COUNT+1];memset(held,0,sizeof(held));
    uint64_t fresh=0;
    int rc;
    if(a->ledger) {
        rc=aios_ledger_observe(a->ledger,held,&fresh);
        if(rc!=AIOS_OK)return rc;
        account_ledger(held,fresh,&next.governor.config,&u);
    }
    aios_resource_sample adjusted;
    if(sample) {
        adjusted=*sample;
        adjusted.external_busy_cores-=credited(a,sample,f->policy.config.max_sample_age_ns);
        sample=&adjusted;
    }
    aios_breakers breakers;
    if(f->breakers_on) {
        aios_pressure raised=AIOS_PRESSURE_NORMAL;
        memcpy(&breakers,&f->breakers,sizeof(breakers));
        observe_breakers(f,&breakers,sample,sat_add(held[AIOS_MEMORY_CLASS_COUNT].reserved,fresh),at,&raised);
        if(sample && breakers.config.lanes_kept) {
            /* Half a lane more, so that rounding does not take one away. */
            double kept=base->reserved_cores+(breakers.config.lanes_kept+0.5)*base->cores_per_lane;
            double most=adjusted.capacity_cores>kept?adjusted.capacity_cores-kept:0;
            if(adjusted.external_busy_cores>most)adjusted.external_busy_cores=most;
        }
        if(sample && (raised==AIOS_PRESSURE_CRITICAL || (raised==AIOS_PRESSURE_WARNING && adjusted.pressure==AIOS_PRESSURE_NORMAL)))
            adjusted.pressure=raised;
    }
    aios_governor before;memcpy(&before,&next.governor,sizeof(before));
    rc=aios_fms_policy_evaluate(&next,sample,&u,at,e);
    if(rc!=AIOS_OK)return rc;

    aios_fms_demand demand=f->demand;
    uint64_t stepped=f->stepped_ns;
    contract_gradually(f,&next,sample,&u,at,e,&demand,&stepped);
    aios_fms_reason reason=next.status.reason;
    demand.reclaim_bytes=0;
    if(reason==AIOS_FMS_PRESSURE ||
       (reason==AIOS_FMS_NO_HEADROOM && lacks_memory(before,sample,&u,at)) || next.status.pressure==AIOS_PRESSURE_WARNING) {
        if(demand.reclaim_requests<UINT64_MAX)demand.reclaim_requests++;
        demand.reclaim_bytes=sat_sub(f->policy.config.warning_available_bytes,sample->available_bytes);
    }

    int stopped=f->breakers_on && no_growth(&breakers);
    if(stopped && !e->drain && e->resident_ceiling>u.drones)
        e->resident_ceiling=next.governor.previous.resident_ceiling=u.drones;
    if(f->breakers_on && sample && aios_breaker_refuses(&breakers,AIOS_BREAKER_SOFT)) {
        uint64_t missing=sat_sub(breakers.config.limit[AIOS_BREAKER_SOFT].clear_bytes,sample->available_bytes);
        if(!demand.reclaim_bytes && demand.reclaim_requests<UINT64_MAX)demand.reclaim_requests++;
        if(missing>demand.reclaim_bytes)demand.reclaim_bytes=missing;
    }

    /* Headroom measured before the latest admission may already be spent, so
       it cannot raise the resident ceiling. */
    if(r && sample && !e->drain && sample->timestamp_ns<=a->last_admission_ns) {
        uint32_t bound=a->publication.drain?r->count:a->publication.resident_ceiling;
        if(e->resident_ceiling>bound) {
            e->resident_ceiling=bound;
            next.governor.previous.resident_ceiling=bound;
        }
    }
    rc=aios_authority_apply_locked(a,e,at);
    if(rc!=AIOS_OK)return rc;
    next.governor.config=*base;
    memcpy(&f->policy,&next,sizeof(next));
    f->demand=demand;f->stepped_ns=stepped;
    if(f->breakers_on)memcpy(&f->breakers,&breakers,sizeof(breakers));
    const aios_ledger_class *all=&held[AIOS_MEMORY_CLASS_COUNT];
    f->evidence_until=0;
    if(sample && sample->quality==AIOS_SAMPLE_FRESH && sample->timestamp_ns && sample->timestamp_ns<=at) {
        uint64_t horizon=sat_add(sample->timestamp_ns,f->policy.config.max_sample_age_ns);
        f->evidence_until=sample->valid_until_ns<horizon?sample->valid_until_ns:horizon;
        f->unpromised=sat_sub(sample->available_bytes,sat_add(all->reserved,fresh));
    }
    f->held_bytes=all->reserved+all->committed;f->budget=0;
    if(a->ledger) {
        /* Nobody can reserve before the authority lock is released. Reserved
           bytes are not yet missing from the measured headroom, so they count
           inside the budget. */
        uint64_t used=sat_sub(held[AIOS_MEMORY_CLASS_COUNT].committed,fresh),budget=0;
        if(!e->drain && !demand.contracted) {
            budget=sat_add(used,sat_sub(sample->available_bytes,base->host_reserve_bytes));
            if(budget>base->memory_cap_bytes)budget=base->memory_cap_bytes;
            if(stopped && budget>f->held_bytes)budget=f->held_bytes;
        }
        f->budget=budget;
        /* Published but without a budget to match: grant nothing further. */
        if(aios_ledger_settle(a->ledger,budget)!=AIOS_OK){a->poisoned=1;return AIOS_INTERNAL;}
    }
    return AIOS_OK;
}

int aios_fms_set_graduated(aios_fms *f,const aios_fms_graduated *g) {
    if(!f || (g && (!g->step_ns || g->reserved)))return AIOS_INVALID;
    int rc=aios_authority_lock(f->authority);if(rc!=AIOS_OK)return rc;
    f->graduated_on=g!=NULL;
    if(g)f->graduated=*g;
    return aios_authority_unlock(f->authority,AIOS_OK);
}
int aios_fms_get_demand(aios_fms *f,aios_fms_demand *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!f || !out)return AIOS_INVALID;
    int rc=aios_authority_lock(f->authority);if(rc!=AIOS_OK)return rc;
    *out=f->demand;
    return aios_authority_unlock(f->authority,AIOS_OK);
}

int aios_fms_set_breakers(aios_fms *f,const aios_breakers_config *c) {
    aios_breakers b;
    if(!f || (c && aios_breakers_init(&b,c)!=AIOS_OK))return AIOS_INVALID;
    int rc=aios_authority_lock(f->authority);if(rc!=AIOS_OK)return rc;
    f->breakers_on=c!=NULL;
    if(c)f->breakers=b;
    return aios_authority_unlock(f->authority,AIOS_OK);
}
int aios_fms_get_breakers(aios_fms *f,aios_breaker_status out[AIOS_BREAKER_COUNT]) {
    if(!f || !out)return AIOS_INVALID;
    int rc=aios_authority_lock(f->authority);if(rc!=AIOS_OK)return rc;
    if(f->breakers_on)memcpy(out,f->breakers.at,sizeof(f->breakers.at));
    else for(int i=0;i<AIOS_BREAKER_COUNT;i++)out[i]=(aios_breaker_status){.state=AIOS_BREAKER_OFF};
    return aios_authority_unlock(f->authority,AIOS_OK);
}
/* The part of the figures that only the authority knows. */
static int complete(aios_fms *f,aios_physical *p) {
    aios_authority *a=f->authority;
    aios_ledger_class all={0};
    if(a->ledger) {
        int rc=aios_ledger_get_class(a->ledger,AIOS_MEMORY_ALL,&all);if(rc!=AIOS_OK)return rc;
        aios_physical_set(p,AIOS_PHYSICAL_RESERVED,AIOS_FIGURE_ACCOUNTED,all.reserved,0);
        aios_physical_set(p,AIOS_PHYSICAL_COMMITTED,AIOS_FIGURE_ACCOUNTED,all.committed,0);
    }
    if(atomic_load_explicit(&a->managed_at,memory_order_acquire))
        aios_physical_set(p,AIOS_PHYSICAL_WORKLOADS,AIOS_FIGURE_MEASURED,atomic_load_explicit(&a->managed_bytes,memory_order_relaxed),0);
    aios_physical_set(p,AIOS_PHYSICAL_PROTECTED,AIOS_FIGURE_DECLARED,
        f->breakers_on?f->breakers.config.limit[AIOS_BREAKER_EMERGENCY].trip_bytes:f->policy.config.governor.host_reserve_bytes,0);
    aios_physical_derive(p);
    return AIOS_OK;
}
int aios_fms_report_physical(aios_fms *f,const aios_physical *p) {
    if(!f || !p || p->size!=sizeof(*p) || !p->timestamp_ns)return AIOS_INVALID;
    aios_physical mine=*p;
    int rc=aios_authority_lock(f->authority);if(rc!=AIOS_OK)return rc;
    if(mine.timestamp_ns<=f->physical.timestamp_ns)rc=AIOS_STALE;
    else rc=complete(f,&mine);
    if(rc==AIOS_OK)f->physical=mine;
    return aios_authority_unlock(f->authority,rc);
}
int aios_fms_get_physical(aios_fms *f,aios_physical *out) {
    if(!f || !out)return AIOS_INVALID;
    aios_physical_init(out);
    int rc=aios_authority_lock(f->authority);if(rc!=AIOS_OK)return rc;
    if(!f->physical.timestamp_ns)rc=AIOS_REFUSED;
    else {*out=f->physical;rc=complete(f,out);}
    return aios_authority_unlock(f->authority,rc);
}
int aios_fms_claim(aios_fms *f,aios_breaker kind,aios_memory_class cls,uint64_t bytes,aios_reservation *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!f || !out || !bytes || (unsigned)cls>=AIOS_MEMORY_CLASS_COUNT || cls==AIOS_MEMORY_PRIVATE_CONTEXT ||
       (kind!=AIOS_BREAKER_ADMISSION && kind!=AIOS_BREAKER_COMPRESSION && kind!=AIOS_BREAKER_RESTORATION))return AIOS_INVALID;
    aios_authority *a=f->authority;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    uint64_t now=0;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(!a->ledger || !f->breakers_on)rc=AIOS_INVALID;
    else rc=aios_authority_time_locked(a,NULL,&now);
    if(rc==AIOS_OK) {
        const aios_breakers *b=&f->breakers;
        aios_ledger_class all;
        rc=aios_ledger_get_class(a->ledger,AIOS_MEMORY_ALL,&all);
        /* Since the tick others may have been given room, or given some back. */
        uint64_t held=all.reserved+all.committed;
        uint64_t room=held>f->held_bytes?sat_sub(f->unpromised,held-f->held_bytes):sat_add(f->unpromised,f->held_bytes-held);
        uint64_t keep=b->config.limit[AIOS_BREAKER_EMERGENCY].trip_bytes;
        int allowed=!a->closing && now<f->evidence_until && !aios_breaker_refuses(b,kind);
        if(kind!=AIOS_BREAKER_COMPRESSION) {
            keep=sat_add(keep,b->config.limit[kind].trip_bytes);
            allowed=allowed && now<aios_authority_growth_locked(a) && !no_growth(b) && !aios_breaker_refuses(b,AIOS_BREAKER_HARD);
            if(room>sat_add(sat_sub(f->budget,held),keep))room=sat_add(sat_sub(f->budget,held),keep);
        }
        if(rc==AIOS_OK && (!allowed || bytes>sat_sub(room,keep)))rc=AIOS_REFUSED;
        if(rc==AIOS_OK)rc=aios_ledger_take(a->ledger,(uint32_t)cls,bytes,out);
        if(rc==AIOS_REFUSED && f->breakers.at[kind].refusals<UINT64_MAX)f->breakers.at[kind].refusals++;
    }
    int u=aios_authority_unlock(a,AIOS_OK);
    if(u!=AIOS_OK) {
        if(rc==AIOS_OK)(void)aios_ledger_rollback(a->ledger,out);
        memset(out,0,sizeof(*out));
        return u;
    }
    return rc;
}

int aios_fms_tick(aios_fms *f,const aios_resource_sample *sample,
                  const aios_resource_usage *usage,uint64_t now,
                  aios_entitlement *published) {
    if(published)memset(published,0,sizeof(*published));
    if(!f || now==UINT64_MAX)return AIOS_INVALID;
    aios_authority *a=f->authority;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    aios_entitlement e;memset(&e,0,sizeof(e));
    aios_registry *r=a->registry;
    if(a->closing)rc=AIOS_REFUSED;
    else if(a->poisoned)rc=AIOS_INTERNAL;
    else if((r!=NULL)==(usage!=NULL))rc=AIOS_INVALID; /* one source of accounting */
    else if(r) {
        rc=aios_registry_lock(r);
        if(rc==AIOS_OK) {
            int published_rc=evaluate_and_publish(f,sample,usage,now,&e);
            rc=aios_registry_unlock(r,AIOS_OK);
            /* A stuck registry after a commit must not leave grants usable. */
            if(rc!=AIOS_OK)a->poisoned=1;
            else rc=published_rc;
        }
    } else rc=evaluate_and_publish(f,sample,usage,now,&e);
    int committed=rc==AIOS_OK;
    rc=aios_authority_unlock(a,rc);
    if(committed && rc==AIOS_OK && published)memcpy(published,&e,sizeof(e));
    return rc;
}

aios_authority *aios_fms_authority(const aios_fms *f){return f->authority;}
int aios_fms_get_status(aios_fms *f,aios_fms_status *out) {
    if(!f || !out)return AIOS_INVALID;
    int rc=aios_authority_lock(f->authority);if(rc!=AIOS_OK)return rc;
    *out=f->policy.status;
    return aios_authority_unlock(f->authority,AIOS_OK);
}

int aios_fms_destroy(aios_fms *f) {
    if(!f)return AIOS_INVALID;
    aios_authority *a=f->authority;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    rc=a->control || a->devices || a->sessions?AIOS_BUSY:aios_authority_revoke_locked(a);
    if(rc==AIOS_OK)a->claimed=0;
    rc=aios_authority_unlock(a,rc);
    if(rc!=AIOS_OK)return rc;
    AIOS_FREE(f);return AIOS_OK;
}
