/* Memory of devices: domains, pieces of memory, and the handles that share them.
 * Native calls and the callbacks of owners happen without the lock; a piece that is
 * on its way out counts until it is gone. */
#include "device_layer.h"

static int same(aios_drone a,aios_drone b) {
    return a.slot==b.slot && a.generation==b.generation && a.registry_id==b.registry_id;
}
static aios_drone identity(const aios_drone *d){aios_drone nobody={0};return d?*d:nobody;}

/* --- with the lock held ------------------------------------------------------ */
static uint64_t *by_purpose(aios_dom *m,uint32_t purpose) {
    return purpose==AIOS_ALLOCATION_SHARED?&m->now.shared_bytes:
        purpose==AIOS_ALLOCATION_SCRATCH?&m->now.scratch_bytes:&m->now.private_bytes;
}
static void idle_bytes(aios_devices *d,const aios_sto *s,int idle) {
    aios_dom *m=DOMAIN(d,s->domain);
    if(s->purpose!=AIOS_ALLOCATION_SCRATCH || s->adopted)return;
    if(idle)m->now.reclaimable_bytes+=s->bytes;else m->now.reclaimable_bytes-=s->bytes;
}
static void commit(aios_devices *d,const aios_sto *s) {
    aios_dom *m=DOMAIN(d,s->domain);
    m->now.allocations++;
    if(s->adopted){m->now.registered_bytes+=s->bytes;d->stats.adopted++;return;}
    m->now.reserved_bytes-=s->bytes;m->now.committed_bytes+=s->bytes;
    *by_purpose(m,s->purpose)+=s->bytes;
    idle_bytes(d,s,1);
    d->stats.allocated++;
}
static void uncommit(aios_devices *d,const aios_sto *s) {
    aios_dom *m=DOMAIN(d,s->domain);
    m->now.allocations--;
    if(s->adopted){m->now.registered_bytes-=s->bytes;d->stats.returned++;return;}
    m->now.committed_bytes-=s->bytes;*by_purpose(m,s->purpose)-=s->bytes;
    d->stats.freed++;
    for(uint32_t i=0;i<d->devices.capacity;i++)if(m->devices>>i&1) {
        aios_dev *v=DEVICE(d,i);
        for(uint32_t k=0;k<v->info.domains;k++)
            if(DOMAIN(d,v->domain[k])==m && m->now.committed_bytes<v->low[0][k])v->low[0][k]=m->now.committed_bytes;
    }
}
/* The last handle or the last pin has gone: if both have, so does the memory. */
static void bury_if_dead(aios_devices *d,uint32_t i) {
    aios_sto *s=STORAGE(d,i);
    if(s->handles || s->pins || s->dying)return;
    idle_bytes(d,s,0);
    s->dying=1;s->next=d->dying;d->dying=i;
}
static void drop_handle(aios_devices *d,uint32_t h) {
    aios_han *a=HANDLE(d,h);
    uint32_t i=a->storage;
    if(a->owner.generation)aios_registry_unhold(d->registry,a->owner);
    aios_table_give(&d->handles,h);
    d->stats.handles_released++;
    STORAGE(d,i)->handles--;
    bury_if_dead(d,i);
}
/* The owner keeps its context from being retired by the registry alone; ending the context
   as a whole gives the handles back. */
static int add_handle(aios_devices *d,uint32_t storage,aios_drone owner,aios_allocation *out) {
    uint32_t h=aios_table_take(&d->handles);
    if(h==NONE)return AIOS_BUSY;
    if(owner.generation) {
        int rc=d->registry?aios_registry_hold(d->registry,owner):AIOS_INVALID;
        if(rc!=AIOS_OK){aios_table_give(&d->handles,h);return rc;}
    }
    aios_han *a=HANDLE(d,h);
    a->storage=storage;a->owner=owner;
    STORAGE(d,storage)->handles++;d->stats.handles_given++;
    *out=NAME(d,aios_allocation,h,a);
    return AIOS_OK;
}
void aios_storage_unpin(aios_devices *d,uint32_t i,int write) {
    aios_sto *s=STORAGE(d,i);
    if(write)s->writers--;
    if(--s->pins)return;
    DOMAIN(d,s->domain)->now.in_flight_bytes-=s->bytes;
    idle_bytes(d,s,1);
    bury_if_dead(d,i);
}
static uint64_t reclaim_domain(aios_devices *d,uint32_t domain,uint64_t bytes) {
    uint64_t freed=0;
    for(uint32_t h=0;h<d->handles.capacity && freed<bytes;h++) {
        const aios_han *a=HANDLE(d,h);
        if(!a->at.used)continue;
        const aios_sto *s=STORAGE(d,a->storage);
        if(s->domain!=domain || s->purpose!=AIOS_ALLOCATION_SCRATCH || s->adopted || s->pins || !s->at.used)continue;
        freed+=s->bytes;
        drop_handle(d,h);
    }
    return freed;
}
uint64_t aios_devices_reclaim(aios_devices *d,uint32_t device,uint64_t bytes) {
    const aios_dev *v=DEVICE(d,device);
    uint64_t freed=0;
    for(uint32_t k=0;k<v->info.domains && freed<bytes;k++)
        if(DOMAIN(d,v->domain[k])->now.reclaimable_bytes)freed+=reclaim_domain(d,v->domain[k],bytes-freed);
    return freed;
}

/* --- without it -------------------------------------------------------------- */
int aios_devices_bury(aios_devices *d) {
    for(;;) {
        int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        uint32_t i=d->dying;
        if(i==NONE)return aios_devices_unlock(d,AIOS_OK);
        aios_sto *s=STORAGE(d,i);
        d->dying=s->next;
        aios_dev *v=DEVICE(d,s->device);
        aios_ada *a=aios_devices_out(d,v->adapter);
        uint32_t index=v->index,domain=0;
        while(v->domain[domain]!=s->domain)domain++;
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        if(!s->adopted)a->ops.free(a->ops.context,index,domain,s->memory,s->bytes);
        else if(s->release)s->release(s->user,s->memory,s->bytes);
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        uncommit(d,s);
        if(s->charged.serial)(void)aios_ledger_release(d->ledger,&s->charged);
        v->storages--;
        aios_table_give(&d->storages,i);
        aios_devices_back(d,a);
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    }
}
static int valid_spec(const aios_allocation_spec *s) {
    return s && s->bytes && !s->reserved && !(s->alignment&(s->alignment-1)) &&
        (s->purpose==AIOS_ALLOCATION_PRIVATE || s->purpose==AIOS_ALLOCATION_SHARED ||
         s->purpose==AIOS_ALLOCATION_SCRATCH) && (!s->queue.generation || s->purpose==AIOS_ALLOCATION_SCRATCH);
}
/* The device through which domain m is used: the one named, that of the queue, or one
   that is there. */
static int choose_device(const aios_devices *d,const aios_allocation_spec *s,const aios_dom *m,uint32_t *out) {
    if(s->queue.generation || s->device.generation) {
        int rc=s->queue.generation?FIND(d,s->queue,queues):FIND(d,s->device,devices);
        if(rc!=AIOS_OK)return rc;
        *out=s->queue.generation?QUEUE(d,s->queue.slot)->device:s->device.slot;
        if(s->device.generation && (s->device.slot!=*out || FIND(d,s->device,devices)!=AIOS_OK))return AIOS_INVALID;
        return !(m->devices>>*out&1)?AIOS_INVALID:DEVICE(d,*out)->state==AIOS_DEVICE_GONE?AIOS_LOST:AIOS_OK;
    }
    for(uint32_t i=1;i<d->devices.capacity;i++)
        if((m->devices>>i&1) && DEVICE(d,i)->state!=AIOS_DEVICE_GONE){*out=i;return AIOS_OK;}
    return AIOS_LOST;
}
/* The lock is held. Room in the budget of the domain and, if coupled, of the host. */
static int charge(aios_devices *d,const aios_dom *m,const aios_dev *v,uint64_t bytes,uint64_t now,aios_reservation *held) {
    if(now>=v->entitlement.expires_ns || !v->level)return AIOS_REFUSED;
    uint64_t budget=aios_devices_budget(d,m,now),used=m->now.committed_bytes+m->now.reserved_bytes;
    if(used>budget || bytes>budget-used)return AIOS_REFUSED;
    if(!m->coupled || !d->ledger)return AIOS_OK;
    return aios_ledger_reserve_clocked(d->ledger,AIOS_MEMORY_DEVICE,NULL,bytes,held);
}
static int create(aios_devices *d,const aios_allocation_spec *spec,const aios_foreign_memory *foreign,
                  aios_allocation *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out || !valid_spec(spec) || (foreign && spec->purpose==AIOS_ALLOCATION_SCRATCH))return AIOS_INVALID;
    int reclaimed=0;
again:;
    uint64_t now=aios_devices_now(d),bytes=spec->bytes,alignment=spec->alignment;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    uint32_t device=0,i=NONE;aios_dom *m=NULL;aios_dev *v=NULL;aios_ada *a=NULL;
    aios_reservation held;memset(&held,0,sizeof(held));
    rc=FIND(d,spec->domain,domains);
    if(rc==AIOS_OK) {
        m=DOMAIN(d,spec->domain.slot);
        if(m->info.kind==AIOS_DOMAIN_HOST)rc=AIOS_REFUSED;
        else rc=choose_device(d,spec,m,&device);
    }
    if(rc==AIOS_OK) {
        v=DEVICE(d,device);
        if(alignment<m->info.alignment)alignment=m->info.alignment;
        if(bytes>UINT64_MAX-(alignment-1))rc=AIOS_INVALID;
        else if(!foreign)bytes=(bytes+alignment-1)&~(alignment-1);
    }
    if(rc==AIOS_OK && !foreign && !d->adapters[v->adapter].ops.allocate)rc=AIOS_REFUSED;
    if(rc==AIOS_OK && !foreign) {
        rc=charge(d,m,v,bytes,now,&held);
        if(rc==AIOS_REFUSED && !reclaimed && v->level && m->now.reclaimable_bytes) {
            /* Scratch that nobody uses gives way, once. */
            uint64_t freed=reclaim_domain(d,spec->domain.slot,bytes);
            v->count.reclaimed_bytes+=freed;reclaimed=1;
            rc=aios_devices_finish(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
            goto again;
        }
    }
    if(rc==AIOS_OK && (i=aios_table_take(&d->storages))==NONE)rc=AIOS_BUSY;
    if(rc!=AIOS_OK) {
        if(held.serial)(void)aios_ledger_rollback(d->ledger,&held);
        return aios_devices_unlock(d,rc);
    }
    aios_sto *s=STORAGE(d,i);
    s->device=device;s->domain=spec->domain.slot;s->bytes=bytes;s->purpose=spec->purpose;s->queue=spec->queue;
    s->charged=held;
    if(foreign) {
        s->adopted=1;s->memory=foreign->memory;s->host=foreign->host;s->release=foreign->release;s->user=foreign->user;
    }
    rc=add_handle(d,i,identity(spec->owner.generation?&spec->owner:NULL),out);
    if(rc!=AIOS_OK) {
        if(held.serial)(void)aios_ledger_rollback(d->ledger,&held);
        aios_table_give(&d->storages,i);
        return aios_devices_unlock(d,rc);
    }
    v->storages++;
    if(foreign){commit(d,s);return aios_devices_unlock(d,AIOS_OK);}
    /* Counted while it is being made. Nobody else knows the handle, and the pin keeps
       everybody away from what is not there yet. */
    s->pins=1;d->new_storages++;
    m->now.reserved_bytes+=bytes;
    if(m->now.reserved_bytes+m->now.committed_bytes>m->now.peak_bytes)
        m->now.peak_bytes=m->now.reserved_bytes+m->now.committed_bytes;
    a=aios_devices_out(d,v->adapter);
    uint32_t index=v->index,domain=0;
    while(v->domain[domain]!=s->domain)domain++;
    rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    aios_native memory={{0,0}};void *host=NULL;
    int made=a->ops.allocate(a->ops.context,index,domain,bytes,alignment,&memory,&host);
    rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_devices_back(d,a);
    s->pins=0;d->new_storages--;
    int orphan=!s->handles;                    /* its context has ended meanwhile */
    if(made==AIOS_OK) {
        s->memory=memory;s->host=host;
        commit(d,s);
        if(held.serial)(void)aios_ledger_commit(d->ledger,&held);
        if(orphan){bury_if_dead(d,i);made=AIOS_STALE;}
        /* Gone meanwhile, and with it what has just been made. */
        else if(v->state==AIOS_DEVICE_GONE){drop_handle(d,out->slot);made=AIOS_LOST;}
    } else {
        m->now.reserved_bytes-=bytes;v->storages--;
        if(!orphan) {
            aios_han *h=HANDLE(d,out->slot);
            if(h->owner.generation)aios_registry_unhold(d->registry,h->owner);
            aios_table_give(&d->handles,out->slot);d->stats.handles_given--;
        }
        aios_table_give(&d->storages,i);
        if(held.serial)(void)aios_ledger_rollback(d->ledger,&held);
        if(made==AIOS_LOST)aios_devices_lose(d,device);
    }
    if(made!=AIOS_OK)memset(out,0,sizeof(*out));
    return aios_devices_finish(d,made);
}
int aios_allocation_create(aios_devices *d,const aios_allocation_spec *s,aios_allocation *out) {
    return create(d,s,NULL,out);
}
int aios_allocation_adopt(aios_devices *d,const aios_allocation_spec *s,const aios_foreign_memory *m,aios_allocation *out) {
    if(!m){if(out)memset(out,0,sizeof(*out));return AIOS_INVALID;}
    return create(d,s,m,out);
}
static int find(const aios_devices *d,aios_allocation h,aios_han **a,aios_sto **s) {
    int rc=FIND(d,h,handles);if(rc!=AIOS_OK)return rc;
    *a=HANDLE(d,h.slot);*s=STORAGE(d,(*a)->storage);
    return AIOS_OK;
}
int aios_allocation_share(aios_devices *d,const aios_drone *holder,aios_allocation h,const aios_drone *with,
                          aios_allocation *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_han *a=NULL;aios_sto *s=NULL;
    rc=find(d,h,&a,&s);
    if(rc==AIOS_OK && !same(a->owner,identity(holder)))rc=AIOS_FOREIGN;
    if(rc==AIOS_OK && DEVICE(d,s->device)->state==AIOS_DEVICE_GONE)rc=AIOS_LOST;
    if(rc==AIOS_OK && s->purpose!=AIOS_ALLOCATION_SHARED)rc=AIOS_REFUSED;
    if(rc==AIOS_OK && s->writers)rc=AIOS_BUSY;
    if(rc==AIOS_OK)rc=add_handle(d,a->storage,identity(with),out);
    return aios_devices_unlock(d,rc);
}
int aios_allocation_release(aios_devices *d,const aios_drone *holder,aios_allocation h) {
    if(!d)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_han *a=NULL;aios_sto *s=NULL;
    rc=find(d,h,&a,&s);
    if(rc==AIOS_OK && !same(a->owner,identity(holder)))rc=AIOS_FOREIGN;
    if(rc==AIOS_OK)drop_handle(d,h.slot);
    return aios_devices_finish(d,rc);
}
static int look(aios_devices *d,aios_allocation h,aios_native *memory,void **host) {
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_han *a=NULL;aios_sto *s=NULL;
    rc=find(d,h,&a,&s);
    if(rc==AIOS_OK && DEVICE(d,s->device)->state==AIOS_DEVICE_GONE)rc=AIOS_LOST;
    if(rc==AIOS_OK && host && !s->host)rc=AIOS_REFUSED;
    if(rc==AIOS_OK && memory)*memory=s->memory;
    if(rc==AIOS_OK && host)*host=s->host;
    return aios_devices_unlock(d,rc);
}
int aios_allocation_native(aios_devices *d,aios_allocation h,aios_native *out) {
    if(out)memset(out,0,sizeof(*out));
    return d && out?look(d,h,out,NULL):AIOS_INVALID;
}
int aios_allocation_host(aios_devices *d,aios_allocation h,void **out) {
    if(out)*out=NULL;
    return d && out?look(d,h,NULL,out):AIOS_INVALID;
}
int aios_allocation_describe(aios_devices *d,aios_allocation h,aios_allocation_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_han *a=NULL;aios_sto *s=NULL;
    rc=find(d,h,&a,&s);
    if(rc==AIOS_OK) {
        out->domain=NAME(d,aios_domain,s->domain,DOMAIN(d,s->domain));
        out->device=NAME(d,aios_device,s->device,DEVICE(d,s->device));
        out->owner=a->owner;out->bytes=s->bytes;out->purpose=s->purpose;out->handles=s->handles;out->pins=s->pins;
        out->adopted=s->adopted;out->lost=DEVICE(d,s->device)->state==AIOS_DEVICE_GONE;
    }
    return aios_devices_unlock(d,rc);
}
int aios_devices_context_drop(aios_devices *d,aios_drone who) {
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    for(uint32_t h=0;h<d->handles.capacity;h++)
        if(HANDLE(d,h)->at.used && same(HANDLE(d,h)->owner,who))drop_handle(d,h);
    return aios_devices_finish(d,AIOS_OK);
}

/* --- domains ------------------------------------------------------------------ */
int aios_device_domain(aios_devices *d,aios_device h,uint32_t index,aios_domain *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out)return AIOS_INVALID;
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_dev *v=NULL;
    rc=aios_devices_find_device(d,h,&v);
    if(rc==AIOS_OK && index>=v->info.domains)rc=AIOS_INVALID;
    if(rc==AIOS_OK)*out=NAME(d,aios_domain,v->domain[index],DOMAIN(d,v->domain[index]));
    return aios_devices_unlock(d,rc);
}
int aios_domain_get_status(aios_devices *d,aios_domain h,aios_domain_status *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!d || !out)return AIOS_INVALID;
    uint64_t now=aios_devices_now(d);
    int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    rc=FIND(d,h,domains);
    if(rc==AIOS_OK) {
        const aios_dom *m=DOMAIN(d,h.slot);
        *out=m->now;out->info=m->info;out->coupled=m->coupled;
        for(uint32_t i=0;i<d->devices.capacity;i++)out->devices+=m->devices>>i&1;
        if(h.slot)out->budget_bytes=aios_devices_budget(d,m,now);
    }
    rc=aios_devices_unlock(d,rc);
    if(rc!=AIOS_OK || h.slot || !d->ledger)return rc;
    /* The memory of the system: what the ledger has, all classes together. */
    aios_ledger_usage u;aios_ledger_class all;
    rc=aios_ledger_get_usage(d->ledger,&u);
    if(rc==AIOS_OK)rc=aios_ledger_get_class(d->ledger,AIOS_MEMORY_ALL,&all);
    if(rc==AIOS_OK) {
        out->budget_bytes=u.budget_bytes;out->reserved_bytes=all.reserved;out->committed_bytes=all.committed;
        out->peak_bytes=u.peak_bytes;out->allocations=u.outstanding;
    }
    return rc;
}
