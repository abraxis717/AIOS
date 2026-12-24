/* Entitled admission: the C/RS publication decides, and the drone is committed
 * while the publication cannot change. */
#include "internal.h"

int aios_registry_bind(aios_registry *r,aios_authority *a) {
    if(!r || !a)return AIOS_INVALID;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(a->closing)rc=AIOS_REFUSED;
    else if(a->registry || a->claimed)rc=AIOS_BUSY;
    else {
        rc=aios_registry_lock(r);
        if(rc==AIOS_OK) {
            if(r->authority || r->count)rc=AIOS_BUSY;
            else {r->authority=a;a->registry=r;}
            rc=aios_registry_unlock(r,rc);
        }
    }
    return aios_authority_unlock(a,rc);
}

static int admit(aios_registry *r,const uint64_t *supplied,aios_drone *out) {
    if(out)*out=(aios_drone){0};
    if(!r || !out)return AIOS_INVALID;
    int rc=aios_registry_lock(r);if(rc!=AIOS_OK)return rc;
    aios_authority *a=r->authority;            /* permanent once set */
    rc=aios_registry_unlock(r,AIOS_OK);
    if(rc!=AIOS_OK)return rc;
    if(!a)return AIOS_INVALID;

    rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    int admitted=0;uint64_t now=0;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else rc=aios_authority_time_locked(a,supplied,&now);
    if(rc==AIOS_OK) {
        const aios_entitlement *p=&a->publication;
        uint32_t ceiling=0;
        if(!a->closing && p->generation && !p->drain && now<p->expires_ns)
            ceiling=p->resident_ceiling;
        rc=aios_registry_lock(r);
        if(rc==AIOS_OK) {
            rc=aios_registry_insert_locked(r,ceiling,out);
            admitted=rc==AIOS_OK;
            int u=aios_registry_unlock(r,AIOS_OK);
            if(u!=AIOS_OK) {
                if(admitted)aios_registry_rollback_locked(r,*out);
                admitted=0;*out=(aios_drone){0};rc=u;a->poisoned=1;
            } else if(admitted)a->last_admission_ns=now;
        }
    }
    int u=aios_authority_unlock(a,AIOS_OK);
    if(u!=AIOS_OK) {
        if(admitted && aios_registry_lock(r)==AIOS_OK) {
            aios_registry_rollback_locked(r,*out);
            (void)aios_registry_unlock(r,AIOS_OK);
        }
        *out=(aios_drone){0};
        return u;
    }
    return rc;
}
int aios_registry_admit_entitled(aios_registry *r,uint64_t now,aios_drone *out) {
    return admit(r,&now,out);
}
int aios_registry_admit_clocked(aios_registry *r,aios_drone *out){return admit(r,NULL,out);}
