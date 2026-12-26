/* The control service. Its lock protects the statistics and the flags only and
 * is never held while anything else is called. Everything in "work" belongs to
 * whoever runs the current cycle. */
#include "internal.h"
#include "aios/control.h"
#include <string.h>

#define NEVER UINT64_MAX
struct aios_control_listener {
    aios_control *control;aios_control_listener *next;
    aios_control_listener_config config;
    uint64_t told;                            /* version of the entitlement; 0: none */
    int active;                               /* being called: stays in the list */
};
#define EARLY 8                           /* asks again soon at most this often */
struct aios_control {
    aios_platform platform;void *mutex;
    aios_thread_ops ops;void *wake,*thread;
    aios_control_config config;
    aios_fms *fms;aios_authority *authority;aios_pool *pool;aios_memory *memory;aios_ledger *ledger;
    int threaded,stopping,poked,cycling;      /* under the lock */
    aios_control_stats stats;                 /* under the lock */
    aios_control_pace wanted;aios_control_pace_stats paced;            /* the same */
    aios_control_listener *listeners;uint32_t listening;               /* the same */

    aios_control_stats work;
    aios_control_pace pace;aios_control_pace_stats pacing;
    uint64_t acquisitions;                    /* as of the latest cycle */
    int executing;                            /* something ran since the one before */
    int elsewhere;                            /* a device has something to do, or somebody waits for one */
    int asked;uint32_t early;                 /* somebody waits for this sample; how often there was none yet */
    uint64_t allocations,quiet_since;         /* no allocation since then */
    uint64_t newest;                          /* time of the latest sample published */
    uint64_t expires;                         /* of the grant in force; NEVER: none */
    uint64_t lowered;                         /* time of the lower ceiling being followed */
    int following,drained;                    /* a contraction is not complete */
    int memory_short;                         /* by the latest publication */
    uint64_t refused;                         /* allocation refusals seen so far */
    uint64_t demanded;                        /* memory shortages the FMS has counted */
    aios_entitlement current;uint64_t version;                /* the latest, and its changes */
};
static int lock(aios_control *c) {
    return c->platform.mutex_lock(c->platform.context,c->mutex)==0?AIOS_OK:AIOS_INTERNAL;
}
static int unlock(aios_control *c,int rc) {
    return c->platform.mutex_unlock(c->platform.context,c->mutex)==0?rc:AIOS_INTERNAL;
}
static uint64_t clock(aios_control *c) {
    uint64_t t;
    return c->platform.monotonic_ns(c->platform.context,&t)==0?t:0;
}
static void record(aios_control_latency *l,uint64_t from,uint64_t to) {
    l->last_ns=to>from?to-from:0;l->count++;
    if(l->last_ns>l->max_ns)l->max_ns=l->last_ns;
}

/* Tells the listeners of a request (NULL: of the entitlement in force, those that do
   not know it). One in the middle of its call stays in the list, so that the way on
   is still there afterwards. Returns how many were told. */
static uint32_t tell(aios_control *c,const aios_reclaim_request *r) {
    uint32_t told=0;
    if(lock(c)!=AIOS_OK)return 0;
    for(aios_control_listener *l=c->listeners;l;l=l->next) {
        if(r?!l->config.reclaim:!l->config.changed || l->told==c->version)continue;
        l->active=1;told++;
        if(!r)l->told=c->version;
        if(unlock(c,AIOS_OK)!=AIOS_OK)return told;
        if(r)l->config.reclaim(l->config.user,r);
        else l->config.changed(l->config.user,&c->current);
        if(lock(c)!=AIOS_OK)return told;
        l->active=0;
    }
    (void)unlock(c,AIOS_OK);
    return told;
}
static void ask(aios_control *c,uint64_t bytes,uint32_t cause) {
    aios_reclaim_request r={c->work.requests+1,bytes,cause,c->work.lanes};
    if(c->config.reclaim)c->config.reclaim(c->config.user,&r);
    if(tell(c,&r) || c->config.reclaim)c->work.requests++;
}

/* Hands evidence, or its absence, to the FMS and notes what it published. */
static void publish(aios_control *c,const aios_resource_sample *s) {
    aios_control_stats *w=&c->work;
    aios_entitlement e;
    uint64_t t0=clock(c);
    int rc=aios_fms_tick(c->fms,s,NULL,t0,&e);
    uint64_t t1=clock(c);
    if(rc!=AIOS_OK){w->publication_errors++;return;}      /* the old grant expires */
    w->publications++;record(&w->publishing,t0,t1);
    aios_fms_status status;aios_fms_demand demand;
    if(aios_fms_get_status(c->fms,&status)!=AIOS_OK || aios_fms_get_demand(c->fms,&demand)!=AIOS_OK)return;

    uint32_t before=w->lanes;
    w->lanes=e.permitted?e.lane_ceiling:0;
    c->expires=e.drain?NEVER:e.expires_ns;
    if(w->lanes<before) {
        w->contractions++;
        if(s && s->timestamp_ns)record(&w->reaction,s->timestamp_ns,t1);
        c->lowered=t1;c->following=1;c->drained=0;
    } else if(w->lanes>before) {
        w->recoveries++;c->following=0;
    }
    int warned=status.pressure==AIOS_PRESSURE_WARNING,critical=status.pressure==AIOS_PRESSURE_CRITICAL;
    /* Without headroom the FMS says whether memory is what is missing. */
    int demanded=demand.reclaim_requests!=c->demanded;
    c->demanded=demand.reclaim_requests;
    c->memory_short=s && ((status.reason==AIOS_FMS_NO_HEADROOM && demanded) ||
        ((warned || critical) && (status.reason==AIOS_FMS_PRESSURE || status.reason==AIOS_FMS_CONTRACTED)));
    w->phase=status.reason==AIOS_FMS_GRANTED || status.reason==AIOS_FMS_ADMISSION_ONLY?AIOS_CONTROL_STEADY:
        status.reason==AIOS_FMS_RECOVERING?AIOS_CONTROL_RECOVERING:AIOS_CONTROL_CONTRACTED;
    if(!c->version || w->lanes!=before || e.drain!=c->current.drain ||
       !e.resident_ceiling!=!c->current.resident_ceiling)c->version++;
    c->current=e;
    (void)tell(c,NULL);
    if(c->memory_short)ask(c,demand.reclaim_bytes,w->lanes?AIOS_RECLAIM_WARNING:AIOS_RECLAIM_CRITICAL);
}
static void observe(aios_control *c) {
    aios_control_stats *w=&c->work;
    aios_resource_sample s;memset(&s,0,sizeof(s));
    uint64_t t0=clock(c);
    int rc=c->config.sample(c->config.source,&s);
    uint64_t now=clock(c);
    record(&w->sampling,t0,now);
    if(rc==AIOS_BUSY){w->waiting++;c->early=c->asked?c->early+1:0;}
    else if(rc!=AIOS_OK) {
        w->failures++;c->early=0;
        publish(c,NULL);
        return;
    } else {
        w->samples++;c->early=s.quality==AIOS_SAMPLE_PENDING?c->early+1:0;
        if(s.quality==AIOS_SAMPLE_FRESH && s.timestamp_ns && s.timestamp_ns<=c->newest) {
            /* Seeing the same measurement again is not evidence of anything. */
            if(s.timestamp_ns==c->newest)w->duplicates++;else w->out_of_order++;
        } else {
            if(s.quality==AIOS_SAMPLE_FRESH && s.valid_until_ns>now) {
                if(s.timestamp_ns<=now)c->newest=s.timestamp_ns;
            } else if(s.quality==AIOS_SAMPLE_PENDING)w->pending++;
            else if(s.quality==AIOS_SAMPLE_INVALID)w->invalid++;
            else w->stale++;
            publish(c,&s);
            return;
        }
    }
    if(now>=c->expires){w->expirations++;publish(c,NULL);}
}
/* Allocations refused although the host is well: owners may be able to help. */
static void exhaustion(aios_control *c) {
    uint64_t refused=0;
    aios_memory_stats m;aios_ledger_usage l;aios_pool_stats p;
    if(c->memory && aios_memory_get_stats(c->memory,&m)==AIOS_OK)refused+=m.refused_space+m.refused_blocks;
    if(c->ledger && aios_ledger_get_usage(c->ledger,&l)==AIOS_OK)refused+=l.refusals;
    if(c->pool && aios_pool_get_stats(c->pool,&p)==AIOS_OK)refused+=p.scratch_failures;
    int more=refused>c->refused;
    c->refused=refused;
    if(!more || c->work.phase!=AIOS_CONTROL_STEADY)return;
    /* Idle scratch may be all that is missing. Lanes make it again on demand. */
    if(c->pool)(void)aios_pool_trim(c->pool);
    c->work.exhaustions++;
    ask(c,0,AIOS_RECLAIM_EXHAUSTED);
}
/* Whatever the lower ceiling left behind, in order: tickets, scratch, pages. */
static void follow(aios_control *c) {
    aios_control_stats *w=&c->work;
    if(c->following) {
        aios_lane_status lanes;
        if(!c->drained) {
            if(aios_authority_lanes(c->authority,&lanes)!=AIOS_OK || lanes.executing>w->lanes)goto unfinished;
            c->drained=1;record(&w->draining,c->lowered,clock(c));
        }
        aios_pool_stats p;
        if(c->pool && (aios_pool_get_stats(c->pool,&p)!=AIOS_OK || p.scratch_total>w->lanes))goto unfinished;
    }
    if(c->memory && c->memory_short) {
        aios_memory_stats m;uint64_t bytes=0;
        if(aios_memory_get_stats(c->memory,&m)==AIOS_OK && m.retained_bytes)
            (void)aios_memory_trim(c->memory,&bytes);
        w->trimmed_bytes+=bytes;
    }
    if(c->following){c->following=0;record(&w->reclaiming,c->lowered,clock(c));}
    if(w->phase==AIOS_CONTROL_CONTRACTING)w->phase=AIOS_CONTROL_CONTRACTED;
    return;
unfinished:
    if(w->phase==AIOS_CONTROL_CONTRACTED)w->phase=AIOS_CONTROL_CONTRACTING;
}
/* Whether anything runs or has run, and pages that nobody has needed for a while. */
static void rest(aios_control *c) {
    aios_counters n;uint32_t executing=0;
    if(aios_authority_snapshot(c->authority,NULL,&n,&executing)==AIOS_OK) {
        c->executing=executing || c->elsewhere || n.acquisitions!=c->acquisitions;
        c->acquisitions=n.acquisitions;
    }
    aios_memory_stats m;
    if(!c->pace.trim_after_ns || !c->memory || aios_memory_get_stats(c->memory,&m)!=AIOS_OK)return;
    uint64_t now=clock(c);
    if(m.allocations!=c->allocations || !c->quiet_since){c->allocations=m.allocations;c->quiet_since=now;return;}
    if(now-c->quiet_since<c->pace.trim_after_ns || now<c->quiet_since ||
       !m.retained_bytes || m.retained_bytes<c->pace.trim_bytes)return;
    uint64_t bytes=0;
    (void)aios_memory_trim(c->memory,&bytes);
    c->pacing.idle_trims++;c->pacing.idle_trimmed_bytes+=bytes;
    c->quiet_since=now;                        /* what the host declined can wait */
}
/* Hands out the statistics and takes the latest settings in. */
static int publish_stats(aios_control *c) {
    int rc=lock(c);if(rc!=AIOS_OK)return rc;
    c->stats=c->work;c->paced=c->pacing;c->pace=c->wanted;
    return unlock(c,AIOS_OK);
}
/* After the host, whose pressure counts for devices that use its memory. A runtime
   without devices has nothing to look for here. */
static void devices(aios_control *c) {
    c->elsewhere=0;
    aios_devices *d=aios_devices_visit(c->authority);
    if(!d)return;
    (void)aios_devices_observe(d);
    c->elsewhere=aios_devices_outstanding(d)!=0;
    aios_devices_leave(c->authority);
}
static int cycle(aios_control *c) {
    c->work.cycles++;
    observe(c);
    devices(c);
    follow(c);
    exhaustion(c);
    rest(c);
    return publish_stats(c);
}
static uint64_t interval(aios_control *c) {
    uint64_t i=c->config.interval_ns;
    /* A source that needs a moment more was asked too early, not in vain. Not for ever: one
       that never has anything to say is asked at the usual pace. */
    c->asked=c->early && c->early<=EARLY;
    if(c->asked)return i/4+1;
    if(c->pace.idle_interval_ns<=i || c->executing || c->work.phase!=AIOS_CONTROL_STEADY)return i;
    c->pacing.stretched++;
    return c->pace.idle_interval_ns;
}
/* 1: sample now. Otherwise *next is when to look again. */
static int look(aios_control *c,uint64_t *next) {
    uint64_t t0=clock(c);
    *next=c->config.interval_ns;
    int rc=c->pace.look(c->pace.source,next);
    record(&c->pacing.looking,t0,clock(c));
    c->pacing.looks++;
    if(rc==1)c->pacing.alarms++;
    else if(rc!=0){c->pacing.blind++;*next=c->config.interval_ns;}
    if(!*next)*next=1;
    return rc!=0;
}

static void service(void *argument) {
    aios_control *c=argument;
    uint64_t blind=0,alarms=0;
    for(;;) {
        if(cycle(c)!=AIOS_OK)return;
        /* Time is what the clock says, or what has been waited out if more: a
           clock that stands still must not stop the sampling. */
        uint64_t begun=clock(c),waited=0,step=c->config.interval_ns/64+1,length=interval(c);
        /* A question that could not be answered waits for the next sample, which
           says what is wrong. After an alarm there is a pause, in case the sample
           does not agree with it. */
        uint64_t look_at=blind!=c->pacing.blind?NEVER:alarms!=c->pacing.alarms?step:0;
        blind=c->pacing.blind;alarms=c->pacing.alarms;
        for(;;) {
            uint64_t now=clock(c),spent=now>begun?now-begun:0;
            if(waited>spent)spent=waited;
            if(spent>=length)break;
            uint64_t pause=length-spent;
            if(c->pace.look && look_at!=NEVER) {
                if(spent>=look_at) {
                    uint64_t next;
                    if(look(c,&next)){c->asked=1;break;}
                    look_at=next<NEVER-spent?spent+next:NEVER-1;
                    continue;
                }
                if(look_at-spent<pause)pause=look_at-spent;
            }
            if(c->expires!=NEVER && c->expires>now && c->expires-now<pause)pause=c->expires-now;
            /* Look at an unfinished contraction early, then ever more rarely. */
            if(c->following && step<pause){pause=step;step*=2;}
            if(lock(c)!=AIOS_OK)return;
            int rc=c->stopping || c->poked?0:c->ops.cond_timedwait(c->ops.context,c->wake,c->mutex,pause);
            int stop=c->stopping || rc<0,poked=c->poked;
            c->poked=0;
            if(unlock(c,AIOS_OK)!=AIOS_OK || stop)return;
            if(poked)c->asked=1;
            if(poked || clock(c)>=c->expires)break;
            if(rc==1)waited+=pause;
            if(!c->following)continue;
            follow(c);
            if(publish_stats(c)!=AIOS_OK)return;
        }
    }
}

int aios_control_set_pace(aios_control *c,const aios_control_pace *p) {
    if(!c || (p && ((p->idle_interval_ns && p->idle_interval_ns<c->config.interval_ns) ||
                    (p->trim_bytes && !p->trim_after_ns))))return AIOS_INVALID;
    aios_control_pace none;memset(&none,0,sizeof(none));
    int rc=lock(c);if(rc!=AIOS_OK)return rc;
    c->wanted=p?*p:none;c->poked=1;
    if(c->threaded && c->ops.cond_signal(c->ops.context,c->wake)!=0)rc=AIOS_INTERNAL;
    return unlock(c,rc);
}
int aios_control_get_pace_stats(aios_control *c,aios_control_pace_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!c || !out)return AIOS_INVALID;
    int rc=lock(c);if(rc!=AIOS_OK)return rc;
    *out=c->paced;
    return unlock(c,AIOS_OK);
}

int aios_control_listen(aios_control *c,const aios_control_listener_config *config,aios_control_listener **out) {
    if(out)*out=NULL;
    if(!c || !config || !out || (!config->reclaim && !config->changed))return AIOS_INVALID;
    aios_control_listener *l=AIOS_CALLOC(1,sizeof(*l));if(!l)return AIOS_NOMEM;
    l->control=c;l->config=*config;
    int rc=lock(c);
    if(rc==AIOS_OK) {
        if(c->stopping || c->listening>=AIOS_CONTROL_LISTENERS)rc=AIOS_REFUSED;
        else {l->next=c->listeners;c->listeners=l;c->listening++;*out=l;}
        rc=unlock(c,rc);
    }
    if(!*out)AIOS_FREE(l);
    return rc;
}
int aios_control_unlisten(aios_control_listener *l) {
    if(!l)return AIOS_INVALID;
    aios_control *c=l->control;
    int rc=lock(c);if(rc!=AIOS_OK)return rc;
    if(l->active)return unlock(c,AIOS_BUSY);
    aios_control_listener **at=&c->listeners;
    while(*at!=l)at=&(*at)->next;
    *at=l->next;c->listening--;
    rc=unlock(c,AIOS_OK);
    AIOS_FREE(l);
    return rc;
}

int aios_control_step(aios_control *c) {
    if(!c || c->threaded)return AIOS_INVALID;
    int rc=lock(c);if(rc!=AIOS_OK)return rc;
    if(c->cycling)return unlock(c,AIOS_BUSY);
    c->cycling=1;c->poked=0;
    rc=unlock(c,AIOS_OK);if(rc!=AIOS_OK)return rc;
    rc=cycle(c);
    int u=lock(c);if(u!=AIOS_OK)return u;
    c->cycling=0;
    return unlock(c,rc);
}
int aios_control_poke(aios_control *c) {
    if(!c)return AIOS_INVALID;
    int rc=lock(c);if(rc!=AIOS_OK)return rc;
    c->poked=1;
    if(c->threaded && c->ops.cond_signal(c->ops.context,c->wake)!=0)rc=AIOS_INTERNAL;
    return unlock(c,rc);
}
int aios_control_get_stats(aios_control *c,aios_control_stats *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!c || !out)return AIOS_INVALID;
    int rc=lock(c);if(rc!=AIOS_OK)return rc;
    *out=c->stats;
    return unlock(c,AIOS_OK);
}
static void dispose(aios_control *c) {
    if(c->wake)c->ops.cond_destroy(c->ops.context,c->wake);
    if(c->mutex)c->platform.mutex_destroy(c->platform.context,c->mutex);
    AIOS_FREE(c);
}
static int detach(aios_control *c) {
    int rc=aios_authority_lock(c->authority);if(rc!=AIOS_OK)return rc;
    c->authority->control=NULL;
    return aios_authority_unlock(c->authority,AIOS_OK);
}
int aios_control_create(const aios_thread_ops *ops,const aios_control_config *config,
                        aios_fms *f,aios_control **out) {
    if(!out)return AIOS_INVALID;
    *out=NULL;
    if(!config || !config->interval_ns || !config->sample || !f ||
       (ops && !(ops->cond_create && ops->cond_timedwait && ops->cond_signal && ops->cond_destroy &&
                 ops->thread_create && ops->thread_join)))return AIOS_INVALID;
    aios_authority *a=aios_fms_authority(f);
    if(!a->platform.monotonic_ns)return AIOS_INVALID;
    aios_control *c=AIOS_CALLOC(1,sizeof(*c));if(!c)return AIOS_NOMEM;
    c->platform=a->platform;c->config=*config;c->fms=f;c->authority=a;c->expires=NEVER;
    if(ops)c->ops=*ops;
    int rc=AIOS_INTERNAL;
    if(c->platform.mutex_create(c->platform.context,&c->mutex)!=0){c->mutex=NULL;goto fail;}
    if(ops && ops->cond_create(ops->context,&c->wake)!=0){c->wake=NULL;goto fail;}
    rc=aios_authority_lock(a);if(rc!=AIOS_OK)goto fail;
    if(a->poisoned)rc=AIOS_INTERNAL;
    else if(a->closing)rc=AIOS_REFUSED;
    else if(!a->registry)rc=AIOS_INVALID;          /* the FMS needs a source of accounting */
    else if(a->control)rc=AIOS_BUSY;
    else {a->control=c;c->pool=a->pool;c->memory=a->memory;c->ledger=a->ledger;}
    int attached=rc==AIOS_OK;
    rc=aios_authority_unlock(a,rc);
    if(rc!=AIOS_OK){if(attached)a->control=NULL;goto fail;}
    aios_fms_demand d;
    if(aios_fms_get_demand(f,&d)==AIOS_OK)c->demanded=d.reclaim_requests;
    if(ops) {
        c->threaded=1;
        if(ops->thread_create(ops->context,service,c,&c->thread)!=0) {
            rc=detach(c);if(rc!=AIOS_OK)return rc;
            rc=AIOS_INTERNAL;goto fail;
        }
    }
    *out=c;return AIOS_OK;
fail:
    dispose(c);
    return rc;
}
int aios_control_destroy(aios_control *c) {
    if(!c)return AIOS_INVALID;
    int rc=lock(c);if(rc!=AIOS_OK)return rc;
    if(c->cycling || c->listeners)return unlock(c,AIOS_BUSY);
    c->stopping=1;
    if(c->threaded && c->ops.cond_signal(c->ops.context,c->wake)!=0)rc=AIOS_INTERNAL;
    rc=unlock(c,rc);if(rc!=AIOS_OK)return rc;
    if(c->threaded && c->ops.thread_join(c->ops.context,c->thread)!=0)return AIOS_INTERNAL;
    rc=detach(c);if(rc!=AIOS_OK)return rc;
    dispose(c);
    return AIOS_OK;
}
