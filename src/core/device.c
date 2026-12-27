/* Devices: the registry, the adapters, and what is known about each. */
#include "device_layer.h"

#ifndef AIOS_DEVICE_GENERATION_LIMIT
#define AIOS_DEVICE_GENERATION_LIMIT UINT32_MAX
#endif
static atomic_uint_fast64_t next_devices=1;

/* --- tables ---------------------------------------------------------------- */
static aios_place *place(const aios_table *t,uint32_t i) {
    return (aios_place*)(void*)((unsigned char*)t->rows+(size_t)i*t->stride);
}
int aios_table_create(aios_table *t,uint32_t capacity,size_t stride) {
    if(!(t->rows=AIOS_CALLOC(capacity,stride)))return AIOS_NOMEM;
    t->stride=stride;t->capacity=capacity;t->free=0;t->count=0;
    for(uint32_t i=0;i<capacity;i++)place(t,i)->next=i+1<capacity?i+1:NONE;
    return AIOS_OK;
}
uint32_t aios_table_take(aios_table *t) {
    uint32_t i=t->free;
    if(i==NONE)return NONE;
    aios_place *p=place(t,i);
    t->free=p->next;t->count++;
    uint32_t generation=p->generation+1;
    memset(p,0,t->stride);
    p->generation=generation;p->used=1;p->next=NONE;
    return i;
}
void aios_table_give(aios_table *t,uint32_t i) {
    aios_place *p=place(t,i);
    p->used=0;t->count--;
    /* A place whose generations are used up stays empty for good. */
    if(p->generation<AIOS_DEVICE_GENERATION_LIMIT){p->next=t->free;t->free=i;}
}
uint32_t aios_table_exhausted(const aios_table *t) {
    uint32_t n=0;
    for(uint32_t i=0;i<t->capacity;i++)n+=!place(t,i)->used && place(t,i)->generation>=AIOS_DEVICE_GENERATION_LIMIT;
    return n;
}
int aios_table_find(const aios_table *t,uint32_t slot,uint32_t generation) {
    if(slot>=t->capacity || !generation || generation>place(t,slot)->generation)return AIOS_FOREIGN;
    const aios_place *p=place(t,slot);
    return p->used && p->generation==generation?AIOS_OK:AIOS_STALE;
}

/* --- the lock and what surrounds it ----------------------------------------- */
int aios_devices_lock(aios_devices *d) {
    return d->platform.mutex_lock(d->platform.context,d->mutex)==0?AIOS_OK:AIOS_INTERNAL;
}
int aios_devices_unlock(aios_devices *d,int rc) {
    return d->platform.mutex_unlock(d->platform.context,d->mutex)==0?rc:AIOS_INTERNAL;
}
static int enter(aios_devices *d){return d?aios_devices_lock(d):AIOS_INVALID;}
uint64_t aios_devices_now(const aios_devices *d) {
    uint64_t t;
    return d->platform.monotonic_ns(d->platform.context,&t)==0?t:0;
}
void aios_devices_wake(aios_devices *d) {
    d->again=1;
    if(d->asleep)(void)d->ops.cond_signal(d->ops.context,d->wake);
}
void aios_devices_change(aios_devices *d,aios_dev *v) {
    if(!v->changed && d->config.changed){v->changed=1;d->changes++;}
}
/* Whoever waits for calls or callbacks to be over sleeps on the same condition as those
   who wait for a fence. */
static void quieter(aios_devices *d) {
    if(d->sleepers)(void)d->ops.cond_broadcast(d->ops.context,d->over);
}
aios_ada *aios_devices_out(aios_devices *d,uint32_t adapter) {
    aios_ada *a=&d->adapters[adapter];
    a->users++;d->busy++;
    return a;
}
void aios_devices_back(aios_devices *d,aios_ada *a) {
    if(!--a->users)quieter(d);
    aios_devices_idle(d);
}
void aios_devices_idle(aios_devices *d){if(!--d->busy)quieter(d);}
/* The lock is held. Waits until *count is 0; without threads there is no waiting. */
static int quiet(aios_devices *d,const uint32_t *count) {
    while(*count) {
        if(!d->threaded)return AIOS_BUSY;
        d->sleepers++;
        int rc=d->ops.cond_wait(d->ops.context,d->over,d->mutex);
        d->sleepers--;
        if(rc!=0)return AIOS_INTERNAL;
    }
    return AIOS_OK;
}
static int tell(aios_devices *d) {
    for(;;) {
        int rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        aios_device which={0,0,0};int found=0;
        for(uint32_t i=0;d->changes && i<d->devices.capacity && !found;i++) {
            aios_dev *v=DEVICE(d,i);
            if(!v->at.used || !v->changed)continue;
            v->changed=0;d->changes--;found=1;
            which=NAME(d,aios_device,i,v);
        }
        if(found)d->busy++;
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK || !found)return rc;
        d->config.changed(d->config.user,which);
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        aios_devices_idle(d);
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    }
}
int aios_devices_finish(aios_devices *d,int rc) {
    int bury=d->dying!=NONE,changes=d->changes!=0,u=aios_devices_unlock(d,AIOS_OK);
    if(u==AIOS_OK && bury)u=aios_devices_bury(d);
    if(u==AIOS_OK && changes)u=tell(d);
    return u==AIOS_OK?rc:u;
}
int aios_devices_find_device(const aios_devices *d,aios_device h,aios_dev **out) {
    int rc=FIND(d,h,devices);
    if(rc==AIOS_OK)*out=DEVICE(d,h.slot);
    return rc;
}
aios_devices *aios_devices_visit(aios_authority *a) {
    if(aios_authority_lock(a)!=AIOS_OK)return NULL;
    aios_devices *d=a->devices;
    if(d)a->visitors++;
    if(aios_authority_unlock(a,AIOS_OK)!=AIOS_OK)return NULL;
    return d;
}
void aios_devices_leave(aios_authority *a) {
    if(aios_authority_lock(a)!=AIOS_OK)return;
    a->visitors--;
    (void)aios_authority_unlock(a,AIOS_OK);
}
uint32_t aios_devices_outstanding(aios_devices *d) {
    if(aios_devices_lock(d)!=AIOS_OK)return 0;
    uint32_t n=d->stats.outstanding+d->stats.submitting+d->stats.waiting+d->stats.granted;
    (void)aios_devices_unlock(d,AIOS_OK);
    return n;
}

/* --- finding devices --------------------------------------------------------- */
void aios_device_limits_defaults(aios_device_limits *l) {
    if(!l)return;
    memset(l,0,sizeof(*l));
    l->interval_ns=UINT64_C(125000000);l->max_sample_age_ns=UINT64_C(4000000000);
    l->operations=64;l->warning_operations=16;l->recovery_samples=2;
}
static int valid_limits(const aios_device_limits *l) {
    return l->warning_operations<=l->operations && l->unmeasured<=1 &&
        !(l->warning_available_bytes && l->critical_available_bytes>l->warning_available_bytes);
}
static int valid_backend(const aios_backend *b) {
    if(!b || b->size!=sizeof(*b) || b->version!=AIOS_BACKEND_VERSION || !b->name || !b->count ||
       !b->describe || !b->sample || (b->allocate && !b->free) || (b->queue_create && !b->queue_destroy) ||
       (b->copy && !b->fence_query) || (b->fence_wait && !b->fence_query))return 0;
    size_t n=0;
    for(;n<16 && b->name[n];n++) {
        char c=b->name[n];
        if(!((c>='a' && c<='z') || (c>='0' && c<='9') || c=='-'))return 0;
    }
    return n && n<16;
}
/* What an adapter says is copied into tables: it must fit. */
static int valid_info(const aios_device_info *i) {
    if(i->device_class<AIOS_DEVICE_CPU || i->device_class>AIOS_DEVICE_SIMULATED ||
       i->domains>AIOS_DEVICE_DOMAINS || i->engines>AIOS_DEVICE_ENGINES)return 0;
    for(uint32_t k=0;k<i->domains;k++) {
        uint32_t kind=i->domain[k].kind;
        if(kind!=AIOS_DOMAIN_DEVICE && kind!=AIOS_DOMAIN_UNIFIED && kind!=AIOS_DOMAIN_PINNED)return 0;
        uint64_t align=i->domain[k].alignment;
        if(align&(align-1))return 0;
    }
    return 1;
}
/* The lock is held. Finds the domain that is the same memory, or makes one. */
static uint32_t join_domain(aios_devices *d,uint32_t device,uint32_t k) {
    aios_dev *v=DEVICE(d,device);
    const aios_domain_info *info=&v->info.domain[k];
    uint32_t ordinal=0,i=NONE;
    for(uint32_t n=0;n<k;n++)ordinal+=v->info.domain[n].kind==info->kind;
    if(d->bodies[v->body].known && info->kind!=AIOS_DOMAIN_PINNED)
        for(uint32_t n=0;n<d->domains.capacity && i==NONE;n++) {
            const aios_dom *m=DOMAIN(d,n);
            if(m->at.used && !m->lost && m->body==v->body && m->info.kind==info->kind && m->ordinal==ordinal)i=n;
        }
    if(i==NONE) {
        i=aios_table_take(&d->domains);        /* there are four for every device */
        aios_dom *m=DOMAIN(d,i);
        m->info=*info;m->body=v->body;m->ordinal=ordinal;
        m->coupled=info->kind!=AIOS_DOMAIN_DEVICE;
        if(!m->info.alignment)m->info.alignment=1;
    }
    DOMAIN(d,i)->devices|=UINT64_C(1)<<device;
    return i;
}
static uint32_t join_body(aios_devices *d,const aios_device_info *info) {
    int known=(info->known&AIOS_KNOWN_IDENTITY)!=0;
    uint32_t free=NONE;
    for(uint32_t i=0;i<d->devices.capacity;i++) {
        aios_bod *b=&d->bodies[i];
        if(!b->users){if(free==NONE)free=i;}
        else if(known && b->known && !memcmp(b->identity,info->identity,16)){b->users++;return i;}
    }
    aios_bod *b=&d->bodies[free];              /* as many as devices */
    memset(b,0,sizeof(*b));
    b->users=1;b->known=known;memcpy(b->identity,info->identity,16);
    return free;
}
static uint32_t install(aios_devices *d,uint32_t adapter,uint32_t index,const aios_device_info *info,
                        const aios_device_limits *l) {
    uint32_t i=aios_table_take(&d->devices);
    if(i==NONE)return NONE;
    aios_dev *v=DEVICE(d,i);
    v->adapter=adapter;v->index=index;v->info=*info;v->limits=*l;
    v->info.name[sizeof(v->info.name)-1]=0;
    memset(v->info.backend,0,sizeof(v->info.backend));
    memcpy(v->info.backend,d->adapters[adapter].name,sizeof(v->info.backend));
    v->body=join_body(d,&v->info);
    for(uint32_t k=0;k<v->info.domains;k++)v->domain[k]=join_domain(d,i,k);
    v->entitlement.drain=1;v->reason=AIOS_FMS_NOT_EVALUATED;
    d->adapters[adapter].slot[index]=i;d->adapters[adapter].devices++;
    /* A new device in an old place: nobody may believe what was asked about that one. */
    for(uint32_t n=0;n<d->devices.capacity;n++)DEVICE(d,n)->peers_asked&=~(UINT64_C(1)<<i);
    d->stats.devices_found++;
    aios_devices_change(d,v);
    return i;
}
static void uninstall(aios_devices *d,uint32_t i) {
    aios_dev *v=DEVICE(d,i);
    for(uint32_t k=0;k<v->info.domains;k++) {
        aios_dom *m=DOMAIN(d,v->domain[k]);
        m->devices&=~(UINT64_C(1)<<i);
        if(!m->devices && m->at.used)aios_table_give(&d->domains,v->domain[k]);
    }
    d->bodies[v->body].users--;
    aios_ada *a=&d->adapters[v->adapter];
    if(a->slot[v->index]==i)a->slot[v->index]=NONE;
    a->devices--;
    if(v->changed)d->changes--;
    aios_table_give(&d->devices,i);
}
/* Looks through the devices of one adapter. The lock is held and given up meanwhile;
   d->changing keeps others away from the tables of adapters and devices. */
static int discover(aios_devices *d,uint32_t adapter,uint32_t *found) {
    aios_ada *a=aios_devices_out(d,adapter);
    int rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    uint32_t n=0;
    int said=a->ops.count(a->ops.context,&n),full=0;
    if(n>MAX_DEVICES){n=MAX_DEVICES;full=1;}
    for(uint32_t index=0;said==AIOS_OK && index<n && !full;index++) {
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        uint32_t at=a->slot[index];
        int wanted=at==NONE || DEVICE(d,at)->state==AIOS_DEVICE_GONE;
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        if(!wanted)continue;
        aios_device_info info;aios_device_sample s;
        memset(&info,0,sizeof(info));memset(&s,0,sizeof(s));
        uint64_t before=aios_devices_now(d);
        if(a->ops.describe(a->ops.context,index,&info)!=AIOS_OK || !valid_info(&info))continue;
        int measured=a->ops.sample(a->ops.context,index,&s);
        if(measured==AIOS_LOST || (measured==AIOS_OK && s.state==AIOS_DEVICE_GONE))continue;
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        uint32_t i=install(d,adapter,index,&info,&a->limits);
        if(i==NONE)full=1;
        else {
            aios_dev *v=DEVICE(d,i);
            uint64_t none[AIOS_DEVICE_DOMAINS]={0};
            (*found)++;
            if(!s.timestamp_ns)s.timestamp_ns=before;
            if(!s.valid_until_ns)s.valid_until_ns=UINT64_MAX;
            v->epoch=s.epoch;
            aios_devices_tick(d,i,measured==AIOS_OK?&s:NULL,aios_devices_now(d),none);
        }
        rc=aios_devices_finish(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    }
    rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    aios_devices_back(d,a);
    return said!=AIOS_OK?said:full?AIOS_BUSY:AIOS_OK;
}
static int begin_change(aios_devices *d) {
    if(d->changing)return AIOS_BUSY;
    d->changing=1;return AIOS_OK;
}
/* From any thread, whenever the driver likes. */
static void ring(void *bell) {
    aios_ada *a=bell;aios_devices *d=a->owner;
    if(aios_devices_lock(d)!=AIOS_OK)return;
    d->stats.rings++;a->rang++;
    aios_devices_wake(d);
    (void)aios_devices_unlock(d,AIOS_OK);
}
static int start_observer(aios_devices *d) {
    if(!d->threaded || d->thread)return AIOS_OK;
    void *thread=NULL;
    if(d->ops.thread_create(d->ops.context,aios_devices_observer,d,&thread)!=0)return AIOS_INTERNAL;
    int rc=aios_devices_lock(d);
    d->thread=thread;
    if(rc==AIOS_OK){d->stats.threads=1;rc=aios_devices_unlock(d,AIOS_OK);}
    return rc;
}
/* The lock is held. AIOS_BUSY if something of adapter a is left. */
static int empty(const aios_devices *d,uint32_t a) {
    for(uint32_t i=0;i<d->devices.capacity;i++) {
        const aios_dev *v=DEVICE(d,i);
        if(v->at.used && v->adapter==a && (v->queues || v->storages || v->outstanding))return AIOS_BUSY;
    }
    for(uint32_t i=d->imported;i!=NONE;i=FENCE(d,i)->right)
        if(DEVICE(d,FENCE(d,i)->device)->adapter==a)return AIOS_BUSY;
    return AIOS_OK;
}
/* The lock is held, and given up meanwhile. */
static int detach(aios_devices *d,uint32_t k) {
    aios_ada *a=&d->adapters[k];
    int rc=empty(d,k);if(rc!=AIOS_OK)return rc;
    if(a->ops.notify) {
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        (void)a->ops.notify(a->ops.context,NULL,NULL);
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    }
    rc=quiet(d,&a->users);if(rc!=AIOS_OK)return rc;
    rc=empty(d,k);
    if(rc!=AIOS_OK) {                          /* somebody was quicker: it stays */
        int u=aios_devices_unlock(d,AIOS_OK);if(u!=AIOS_OK)return u;
        if(a->ops.notify)(void)a->ops.notify(a->ops.context,ring,a);
        u=aios_devices_lock(d);
        return u==AIOS_OK?rc:u;
    }
    for(uint32_t i=1;i<d->devices.capacity;i++)
        if(DEVICE(d,i)->at.used && DEVICE(d,i)->adapter==k)uninstall(d,i);
    a->present=0;
    return AIOS_OK;
}
int aios_devices_attach(aios_devices *d,const aios_backend *b,const aios_device_limits *l,uint32_t *found) {
    if(found)*found=0;
    if(!d || !valid_backend(b) || !l || !valid_limits(l))return AIOS_INVALID;
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    rc=begin_change(d);if(rc!=AIOS_OK)return aios_devices_unlock(d,rc);
    uint32_t k=NONE,n=0;
    for(uint32_t i=d->config.devices;i-->0;) {
        if(!d->adapters[i].present)k=i;
        else if(!strcmp(d->adapters[i].name,b->name))rc=AIOS_BUSY;
    }
    if(k==NONE)rc=AIOS_BUSY;
    if(rc==AIOS_OK) {
        aios_ada *a=&d->adapters[k];
        memset(a,0,sizeof(*a));
        a->owner=d;a->present=1;a->ops=*b;a->limits=*l;
        for(size_t i=0;i<15 && b->name[i];i++)a->name[i]=b->name[i];
        a->ops.name=a->name;
        for(uint32_t i=0;i<MAX_DEVICES;i++)a->slot[i]=NONE;
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        int started=start_observer(d);
        if(started==AIOS_OK && b->notify)(void)b->notify(b->context,ring,a);
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        rc=started==AIOS_OK?discover(d,k,&n):started;
        if(rc!=AIOS_OK && rc!=AIOS_BUSY && rc!=AIOS_INTERNAL){int u=detach(d,k);if(u!=AIOS_OK)rc=u;}
        else if(started!=AIOS_OK)a->present=0;
    }
    d->changing=0;
    rc=aios_devices_finish(d,rc);
    if(found)*found=n;
    return rc;
}
int aios_devices_scan(aios_devices *d,uint32_t *found) {
    if(found)*found=0;
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    rc=begin_change(d);if(rc!=AIOS_OK)return aios_devices_unlock(d,rc);
    uint32_t n=0;
    for(uint32_t k=0;k<d->config.devices && rc!=AIOS_INTERNAL;k++)if(d->adapters[k].present) {
        int one=discover(d,k,&n);
        if(one!=AIOS_OK && rc!=AIOS_BUSY)rc=one;
    }
    d->changing=0;
    rc=aios_devices_finish(d,rc);
    if(found)*found=n;
    return rc;
}
int aios_devices_detach(aios_devices *d,const char *name) {
    if(!name)return AIOS_INVALID;
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    rc=begin_change(d);if(rc!=AIOS_OK)return aios_devices_unlock(d,rc);
    rc=AIOS_INVALID;
    for(uint32_t k=0;k<d->config.devices;k++)
        if(d->adapters[k].present && !strcmp(d->adapters[k].name,name)){rc=detach(d,k);break;}
    d->changing=0;
    return aios_devices_finish(d,rc);
}

/* --- asking ------------------------------------------------------------------ */
int aios_devices_list(aios_devices *d,aios_device *out,uint32_t max,uint32_t *count) {
    if(count)*count=0;
    if(!count || (!out && max))return AIOS_INVALID;
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    for(uint32_t i=0;i<d->devices.capacity;i++)if(DEVICE(d,i)->at.used) {
        if(*count<max)out[*count]=NAME(d,aios_device,i,DEVICE(d,i));
        (*count)++;
    }
    return aios_devices_unlock(d,AIOS_OK);
}
int aios_device_describe(aios_devices *d,aios_device h,aios_device_info *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!out)return AIOS_INVALID;
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    aios_dev *v=NULL;
    rc=aios_devices_find_device(d,h,&v);
    if(rc==AIOS_OK)*out=v->info;
    return aios_devices_unlock(d,rc);
}
int aios_device_set_limits(aios_devices *d,aios_device h,const aios_device_limits *l) {
    if(!l || !valid_limits(l))return AIOS_INVALID;
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    aios_dev *v=NULL;
    rc=aios_devices_find_device(d,h,&v);
    if(rc==AIOS_OK && v->adapter==NONE)rc=AIOS_INVALID;           /* the processor has the authority's */
    if(rc==AIOS_OK){v->limits=*l;v->due=0;}                       /* in force with the next publication */
    return aios_devices_unlock(d,rc);
}
void aios_devices_lose(aios_devices *d,uint32_t i) {
    aios_dev *v=DEVICE(d,i);
    if(v->state==AIOS_DEVICE_GONE || v->adapter==NONE)return;
    v->state=AIOS_DEVICE_GONE;d->stats.devices_lost++;
    for(uint32_t k=0;k<v->info.domains;k++) {
        /* Seen through another adapter as well, it is lost there too as soon as that says so. */
        aios_dom *m=DOMAIN(d,v->domain[k]);
        int left=0;
        for(uint32_t n=0;n<d->devices.capacity;n++)
            left|=(m->devices>>n&1) && DEVICE(d,n)->state!=AIOS_DEVICE_GONE;
        m->lost=!left;
    }
    for(uint32_t n=1;n<d->devices.capacity;n++)
        if(DEVICE(d,n)->at.used && DEVICE(d,n)->body==v->body)DEVICE(d,n)->due=0;
    aios_devices_tick(d,i,NULL,aios_devices_now(d),NULL);
    for(uint32_t q=0;v->queues && q<d->queues.capacity;q++)
        if(QUEUE(d,q)->at.used && QUEUE(d,q)->device==i)aios_queue_dismiss(d,q);
    aios_devices_change(d,v);
    aios_devices_wake(d);
}
int aios_device_report_lost(aios_devices *d,aios_device h) {
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    aios_dev *v=NULL;
    rc=aios_devices_find_device(d,h,&v);
    if(rc==AIOS_OK && v->adapter==NONE)rc=AIOS_INVALID;
    if(rc==AIOS_OK)aios_devices_lose(d,h.slot);
    int by_hand=rc==AIOS_OK && !d->threaded;
    rc=aios_devices_finish(d,rc);
    /* One step may have been under way and must not count for this. */
    if(by_hand && aios_devices_step(d,NULL)==AIOS_INTERNAL)return AIOS_INTERNAL;
    return rc;
}
int aios_device_remove(aios_devices *d,aios_device h) {
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    aios_dev *v=NULL;
    rc=aios_devices_find_device(d,h,&v);
    if(rc==AIOS_OK && d->changing)rc=AIOS_BUSY;
    if(rc==AIOS_OK && v->state!=AIOS_DEVICE_GONE)rc=AIOS_REFUSED;
    if(rc==AIOS_OK && (v->queues || v->storages || v->outstanding))rc=AIOS_BUSY;
    for(uint32_t i=d->imported;rc==AIOS_OK && i!=NONE;i=FENCE(d,i)->right)
        if(FENCE(d,i)->device==h.slot)rc=AIOS_BUSY;
    if(rc==AIOS_OK)uninstall(d,h.slot);
    return aios_devices_finish(d,rc);
}
/* The processor: nothing of its own, only what the authority and the FMS say. */
static int processor(aios_devices *d,aios_device_status *out) {
    aios_entitlement e;aios_counters n;uint32_t executing;aios_fms_status f;
    int rc=aios_authority_snapshot(d->authority,&e,&n,&executing);
    if(rc==AIOS_OK)rc=aios_fms_get_status(d->fms,&f);
    if(rc!=AIOS_OK)return rc;
    uint64_t now=aios_devices_now(d);
    out->entitlement.generation=e.generation;out->entitlement.published_ns=e.published_ns;
    out->entitlement.expires_ns=e.expires_ns;out->entitlement.memory_bytes[0]=e.memory_ceiling_bytes;
    out->entitlement.operations=e.lane_ceiling;out->entitlement.transfer_bytes=UINT64_MAX;
    out->entitlement.permitted=e.permitted;out->entitlement.drain=e.drain || !e.generation;
    out->state=AIOS_DEVICE_AVAILABLE;out->pressure=(uint32_t)f.pressure;out->reason=(uint32_t)f.reason;
    out->live=!out->entitlement.drain && now<e.expires_ns;
    out->outstanding=executing;out->begun=out->submitted=n.acquisitions;out->completed=n.retirements;
    out->evaluations=f.evaluations;out->contractions=f.contractions;
    return AIOS_OK;
}
int aios_device_get_status(aios_devices *d,aios_device h,aios_device_status *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!out)return AIOS_INVALID;
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    aios_dev *v=NULL;
    rc=aios_devices_find_device(d,h,&v);
    if(rc==AIOS_OK && v->adapter!=NONE) {
        *out=v->count;
        out->entitlement=v->entitlement;out->sample=v->sample;
        out->state=v->state;out->health=v->health;out->pressure=v->pressure;out->reason=v->reason;
        out->live=!v->entitlement.drain && aios_devices_now(d)<v->entitlement.expires_ns;
        out->queues=v->queues;out->outstanding=v->outstanding;out->waiting=v->waiting;
        out->transfer_bytes=v->transfer;out->shortfall_bytes=v->shortfall;
    }
    rc=aios_devices_unlock(d,rc);
    return rc==AIOS_OK && h.slot==0?processor(d,out):rc;
}
int aios_devices_get_stats(aios_devices *d,aios_devices_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!out)return AIOS_INVALID;
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    *out=d->stats;
    out->devices=d->devices.count;out->queues=d->queues.count-d->new_queues;
    out->allocations=d->storages.count-d->new_storages;
    out->handles=d->handles.count;out->fences=d->fences.count;
    return aios_devices_unlock(d,AIOS_OK);
}

/* --- measuring --------------------------------------------------------------- */
int aios_devices_observe(aios_devices *d) {
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    if(d->observing)return aios_devices_unlock(d,AIOS_BUSY);
    d->observing=1;
    for(uint32_t i=1;i<d->devices.capacity;i++) {
        aios_dev *v=DEVICE(d,i);
        uint64_t before=aios_devices_now(d);
        if(!v->at.used || v->state==AIOS_DEVICE_GONE || before<v->due)continue;
        uint32_t generation=v->at.generation,index=v->index;
        uint64_t base[AIOS_DEVICE_DOMAINS]={0};
        for(uint32_t k=0;k<v->info.domains;k++)base[k]=DOMAIN(d,v->domain[k])->now.committed_bytes;
        aios_ada *a=aios_devices_out(d,v->adapter);
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        aios_device_sample s;memset(&s,0,sizeof(s));
        int measured=a->ops.sample(a->ops.context,index,&s);
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        aios_devices_back(d,a);
        if(!v->at.used || v->at.generation!=generation)continue;
        if(measured==AIOS_LOST)s.state=AIOS_DEVICE_GONE;
        else if(measured!=AIOS_OK)v->count.sample_failures++;
        /* The same measurement again is not evidence of anything. */
        else if(s.timestamp_ns && s.timestamp_ns<=v->newest && s.state!=AIOS_DEVICE_GONE &&
                before<v->entitlement.expires_ns)continue;
        if(!s.timestamp_ns)s.timestamp_ns=before;
        if(!s.valid_until_ns)s.valid_until_ns=UINT64_MAX;
        aios_devices_tick(d,i,measured==AIOS_OK || measured==AIOS_LOST?&s:NULL,aios_devices_now(d),base);
        v->due=v->limits.interval_ns<UINT64_MAX-before?before+v->limits.interval_ns:UINT64_MAX;
        /* What this led to, before the next device is asked. */
        rc=aios_devices_finish(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
    }
    d->observing=0;
    return aios_devices_finish(d,AIOS_OK);
}

/* --- lifecycle --------------------------------------------------------------- */
static void dispose(aios_devices *d) {
    if(d->metadata.serial)(void)aios_ledger_release(d->ledger,&d->metadata);
    if(d->over)d->ops.cond_destroy(d->ops.context,d->over);
    if(d->wake)d->ops.cond_destroy(d->ops.context,d->wake);
    if(d->mutex)d->platform.mutex_destroy(d->platform.context,d->mutex);
    AIOS_FREE(d->fences.rows);AIOS_FREE(d->operations.rows);AIOS_FREE(d->handles.rows);
    AIOS_FREE(d->storages.rows);AIOS_FREE(d->queues.rows);AIOS_FREE(d->domains.rows);
    AIOS_FREE(d->devices.rows);AIOS_FREE(d->place_of);AIOS_FREE(d->waits);AIOS_FREE(d->bodies);
    AIOS_FREE(d->adapters);AIOS_FREE(d);
}
static uint64_t footprint(const aios_devices *d) {
    const aios_table *t[]={&d->devices,&d->domains,&d->queues,&d->storages,&d->handles,&d->operations,&d->fences};
    uint64_t n=sizeof(*d)+(uint64_t)d->config.devices*(sizeof(aios_ada)+sizeof(aios_bod))+
        (uint64_t)d->config.operations*sizeof(aios_wai)+(d->pool?(uint64_t)aios_pool_seats(d->pool)*sizeof(uint32_t):0);
    for(size_t i=0;i<sizeof(t)/sizeof(t[0]);i++)n+=(uint64_t)t[i]->capacity*t[i]->stride;
    return n;
}
static int tables(aios_devices *d) {
    const aios_devices_config *c=&d->config;
    if(!(d->adapters=AIOS_CALLOC(c->devices,sizeof(aios_ada))) || !(d->bodies=AIOS_CALLOC(c->devices,sizeof(aios_bod))) ||
       !(d->waits=AIOS_CALLOC(c->operations,sizeof(aios_wai))) ||
       (d->pool && !(d->place_of=AIOS_CALLOC(aios_pool_seats(d->pool),sizeof(uint32_t)))) ||
       aios_table_create(&d->devices,c->devices,sizeof(aios_dev))!=AIOS_OK ||
       aios_table_create(&d->domains,c->devices*AIOS_DEVICE_DOMAINS,sizeof(aios_dom))!=AIOS_OK ||
       aios_table_create(&d->queues,c->queues,sizeof(aios_que))!=AIOS_OK ||
       aios_table_create(&d->storages,c->allocations,sizeof(aios_sto))!=AIOS_OK ||
       aios_table_create(&d->handles,c->allocations,sizeof(aios_han))!=AIOS_OK ||
       aios_table_create(&d->operations,c->operations,sizeof(aios_ope))!=AIOS_OK ||
       aios_table_create(&d->fences,c->fences,sizeof(aios_fen))!=AIOS_OK)return AIOS_NOMEM;
    for(uint32_t i=0;i<c->operations;i++)d->waits[i].next=i+1<c->operations?i+1:NONE;
    for(uint32_t i=0;d->pool && i<aios_pool_seats(d->pool);i++)d->place_of[i]=NONE;
    return AIOS_OK;
}
/* Device 0 and domain 0. */
static void add_processor(aios_devices *d) {
    uint32_t i=aios_table_take(&d->devices),m=aios_table_take(&d->domains);
    aios_dev *v=DEVICE(d,i);
    if(d->config.host)v->info=*d->config.host;
    v->info.name[sizeof(v->info.name)-1]=0;
    if(!v->info.name[0])memcpy(v->info.name,"processor",sizeof("processor"));
    memset(v->info.backend,0,sizeof(v->info.backend));
    v->info.device_class=AIOS_DEVICE_CPU;v->info.engines=0;
    v->info.domains=1;v->info.domain[0].kind=AIOS_DOMAIN_HOST;v->info.domain[0].host_access=AIOS_SUPPORT_YES;
    v->adapter=NONE;v->state=AIOS_DEVICE_AVAILABLE;v->domain[0]=m;
    d->bodies[0].users=1;
    aios_dom *h=DOMAIN(d,m);
    h->info=v->info.domain[0];h->coupled=1;h->devices=1;
    d->config.host=NULL;
}
static int attach_authority(aios_devices *d) {
    aios_authority *a=d->authority;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(a->closing)rc=AIOS_REFUSED;
    else if(a->devices || a->pool!=d->pool || a->ledger!=d->ledger || a->memory!=d->memory ||
            a->directory!=d->directory)rc=AIOS_BUSY;
    else a->devices=d;
    int attached=rc==AIOS_OK,u=aios_authority_unlock(a,rc);
    if(u!=AIOS_OK && attached)a->devices=NULL;
    return u;
}
void aios_devices_defaults(aios_devices_config *c) {
    if(!c)return;
    memset(c,0,sizeof(*c));
    c->devices=16;c->queues=64;c->allocations=1024;c->operations=256;c->fences=256;
}
int aios_devices_create(const aios_thread_ops *ops,const aios_devices_config *c,aios_fms *f,aios_devices **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!c || !f || !c->devices || c->devices>MAX_DEVICES || !c->queues || c->queues>4096 ||
       !c->allocations || c->allocations>UINT32_C(1)<<20 || !c->operations || c->operations>UINT32_C(1)<<20 ||
       !c->fences || c->fences>UINT32_C(1)<<20 || c->reserved ||
       (c->poll_max_ns && c->poll_min_ns>c->poll_max_ns) ||
       (ops && !(ops->cond_create && ops->cond_wait && ops->cond_timedwait && ops->cond_signal &&
                 ops->cond_broadcast && ops->cond_destroy && ops->thread_create && ops->thread_join)))return AIOS_INVALID;
    aios_authority *a=aios_fms_authority(f);
    if(!a->platform.monotonic_ns)return AIOS_INVALID;
    aios_devices *d=AIOS_CALLOC(1,sizeof(*d));if(!d)return AIOS_NOMEM;
    d->platform=a->platform;d->config=*c;d->authority=a;d->fms=f;
    if(ops){d->ops=*ops;d->threaded=1;}
    if(!d->config.poll_max_ns)d->config.poll_max_ns=UINT64_C(1000000);
    if(!d->config.poll_min_ns)d->config.poll_min_ns=d->config.poll_max_ns<20000?d->config.poll_max_ns:20000;
    d->granted=d->active=d->active_end=d->imported=d->dying=NONE;
    int rc=aios_authority_lock(a);if(rc!=AIOS_OK)goto fail;
    d->registry=a->registry;d->ledger=a->ledger;d->memory=a->memory;d->directory=a->directory;d->pool=a->pool;
    rc=aios_authority_unlock(a,AIOS_OK);if(rc!=AIOS_OK)goto fail;
    rc=tables(d);if(rc!=AIOS_OK)goto fail;
    if(d->ledger) {
        rc=aios_ledger_take(d->ledger,AIOS_MEMORY_RUNTIME_METADATA,footprint(d),&d->metadata);
        if(rc!=AIOS_OK)goto fail;
        (void)aios_ledger_commit(d->ledger,&d->metadata);
    }
    rc=AIOS_INTERNAL;
    if(d->platform.mutex_create(d->platform.context,&d->mutex)!=0){d->mutex=NULL;goto fail;}
    if(ops && ops->cond_create(ops->context,&d->wake)!=0){d->wake=NULL;goto fail;}
    if(ops && ops->cond_create(ops->context,&d->over)!=0){d->over=NULL;goto fail;}
    d->id=atomic_fetch_add_explicit(&next_devices,1,memory_order_relaxed);
    add_processor(d);
    if(d->pool){rc=aios_pool_serve(d->pool,1);if(rc!=AIOS_OK)goto fail;}
    rc=attach_authority(d);
    if(rc!=AIOS_OK){if(d->pool)(void)aios_pool_serve(d->pool,0);goto fail;}
    *out=d;return AIOS_OK;
fail:
    dispose(d);
    return rc;
}
static int left(const aios_devices *d) {
    return d->operations.count || d->storages.count || d->handles.count || d->queues.count || d->fences.count;
}
int aios_devices_destroy(aios_devices *d) {
    int rc=enter(d);if(rc!=AIOS_OK)return rc;
    if(left(d) || d->changing)return aios_devices_unlock(d,AIOS_BUSY);
    rc=quiet(d,&d->busy);if(rc!=AIOS_OK)return aios_devices_unlock(d,rc);
    if(left(d) || d->changing)return aios_devices_unlock(d,AIOS_BUSY);       /* made by one of those */
    d->changing=1;                             /* nobody attaches any more */
    rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    /* From here on no control service, snapshot or retiring context finds it. */
    aios_authority *a=d->authority;
    for(;;) {
        rc=aios_authority_lock(a);if(rc!=AIOS_OK)return rc;
        int visited=a->visitors!=0;
        if(!visited)a->devices=NULL;
        rc=aios_authority_unlock(a,AIOS_OK);if(rc!=AIOS_OK)return rc;
        rc=aios_devices_lock(d);if(rc!=AIOS_OK)return rc;
        if(!visited)break;
        /* One of them is here now, and does not stay long. */
        if(!d->threaded || d->ops.cond_timedwait(d->ops.context,d->over,d->mutex,100000)<0) {
            d->changing=0;return aios_devices_unlock(d,AIOS_BUSY);
        }
        rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    }
    for(uint32_t k=0;k<d->config.devices;k++)if(d->adapters[k].present) {
        rc=detach(d,k);if(rc!=AIOS_OK)return aios_devices_unlock(d,rc);
    }
    d->stopping=1;
    if(d->threaded)(void)d->ops.cond_signal(d->ops.context,d->wake);
    rc=aios_devices_unlock(d,AIOS_OK);if(rc!=AIOS_OK)return rc;
    if(d->thread && d->ops.thread_join(d->ops.context,d->thread)!=0)return AIOS_INTERNAL;
    if(d->pool){rc=aios_pool_serve(d->pool,0);if(rc!=AIOS_OK)return rc;}
    dispose(d);
    return AIOS_OK;
}
