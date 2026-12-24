/* The FMS authority: transactional policy evaluation and publication. */
#include "internal.h"
#include "aios/fms.h"
#include <string.h>

struct aios_fms {
    aios_authority *authority;
    aios_fms_policy policy;
};

static uint64_t sat_mul(uint64_t a,uint64_t b) {
    return b && a>UINT64_MAX/b?UINT64_MAX:a*b;
}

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
        }
    }
    int u=aios_authority_unlock(a,rc);
    if(u!=AIOS_OK){
        if(rc==AIOS_OK)a->claimed=0;
        AIOS_FREE(f);return u;
    }
    *out=f;return AIOS_OK;
}

/* Caller holds the authority lock (and the registry lock, if bound). */
static int evaluate_and_publish(aios_fms *f,const aios_resource_sample *sample,
                                const aios_resource_usage *supplied,uint64_t now,
                                aios_entitlement *e) {
    aios_authority *a=f->authority;
    const aios_registry *r=a->registry;
    uint64_t state_bytes=f->policy.config.governor.state_bytes_per_drone;
    /* Judge freshness at the latest time anyone has observed. */
    uint64_t at=now>a->last_now?now:a->last_now;

    aios_resource_usage u;memset(&u,0,sizeof(u));
    if(r) {
        u.drones=r->count;u.resident_bytes=sat_mul(r->count,state_bytes);
    } else u=*supplied;
    u.active_lanes=(uint32_t)a->executing;
    u.scratch_bytes=sat_mul(u.active_lanes,f->policy.config.governor.scratch_bytes_per_lane);

    aios_fms_policy next;memcpy(&next,&f->policy,sizeof(next));
    int rc=aios_fms_policy_evaluate(&next,sample,&u,at,e);
    if(rc!=AIOS_OK)return rc;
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
    if(rc==AIOS_OK)memcpy(&f->policy,&next,sizeof(next));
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
    rc=aios_authority_revoke_locked(a);
    if(rc==AIOS_OK)a->claimed=0;
    rc=aios_authority_unlock(a,rc);
    if(rc!=AIOS_OK)return rc;
    AIOS_FREE(f);return AIOS_OK;
}
