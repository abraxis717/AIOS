#define _GNU_SOURCE
#include "aios/breaker.h"
#include "aios/diagnostics.h"
#include "aios/session.h"
#include "aios/version.h"
#include "../core/internal.h"
#include "parts.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

struct aios_diagnostics {
    aios_platform platform;
    aios_diagnostics_config config;
    char name[33];
    struct sockaddr_un address;
    int listener,wake[2];
    uint64_t started_ns;
    pthread_t thread;
    _Atomic(const aios_placement *) placement;
};
void aios_diagnostics_show_placement(aios_diagnostics *d,const aios_placement *p){atomic_store(&d->placement,p);}
typedef struct {char *at;size_t left;int full;} text;
static void add(text *t,const char *format,...) {
    va_list v;va_start(v,format);
    int n=t->full?0:vsnprintf(t->at,t->left,format,v);
    va_end(v);
    if(n<0 || (size_t)n>=t->left)t->full=1;else{t->at+=n;t->left-=(size_t)n;}
}
#define U(name,value) add(&t,"%s\"%s\":%llu",sep,name,(unsigned long long)(value)),sep=","
#define OPEN(name) add(&t,"%s\"%s\":{",sep,name),sep=""
#define CLOSE() add(&t,"}"),sep=","
#define ABSENT(name) add(&t,"%s\"%s\":null",sep,name),sep=","

static const char *const reasons[]={"not evaluated","granted","admission only","recovering","no sample","untrusted sample",
    "expired sample","replayed sample","pressure","no headroom","contracted","unavailable","lost"};
#define NAMED(table,value) ((unsigned)(value)<sizeof(table)/sizeof(table[0])?table[(unsigned)(value)]:"unknown")
static const char *pressure_name(aios_pressure p) {
    return p==AIOS_PRESSURE_NORMAL?"normal":p==AIOS_PRESSURE_WARNING?"warning":p==AIOS_PRESSURE_CRITICAL?"critical":"unknown";
}
static const char *const phases[]={"idle","steady","contracting","contracted","recovering"};

/* A name comes from a driver: whatever JSON could not hold is replaced. */
static void quoted(text *t,const char *key,const char *value,size_t most) {
    add(t,"\"%s\":\"",key);
    for(size_t i=0;i<most && value[i];i++) {
        unsigned char c=(unsigned char)value[i];
        add(t,"%c",c<0x20 || c>0x7e || c=='"' || c=='\\'?'?':c);
    }
    add(t,"\"");
}
/* Most that are listed, of devices and of workloads. */
#define SHOWN 12
/* At most, in characters: one device with four domains, every number at its longest, and
   what comes after the devices. Fewer are listed rather than none; count has them all. */
#define ONE_DEVICE 1600
#define REST 800
#define ONE_WORKLOAD 1300
/* What devices leave free for workloads: room for a few of them, if there are any. */
static size_t room_for(aios_workloads *w) {
    aios_workloads_stats s;
    if(!w || aios_workloads_get_stats(w,&s)!=AIOS_OK)return 0;
    return 600+ONE_WORKLOAD*(size_t)(s.registered<4?s.registered:4);
}
static int devices(text *out,aios_authority *authority,uint64_t clock_ns,size_t rest) {
    static const char *const classes[]={"unknown","cpu","discrete","integrated","virtual","simulated"};
    static const char *const kinds[]={"unknown","host","device","unified","pinned"};
    static const char *const states[]={"unknown","available","unavailable","gone"};
    text t=*out;const char *sep=",";
    aios_devices *d=aios_devices_visit(authority);
    if(!d){ABSENT("devices");*out=t;return AIOS_OK;}
    aios_device id[SHOWN];uint32_t n=0;
    aios_devices_stats s;
    int rc=aios_devices_list(d,id,SHOWN,&n);
    if(rc==AIOS_OK)rc=aios_devices_get_stats(d,&s);
    if(rc==AIOS_OK) {
        OPEN("devices");
        U("count",n);U("queues",s.queues);U("allocations",s.allocations);U("outstanding",s.outstanding);
        U("submitted",s.submitted);U("completed",s.completed);U("failed",s.failed);U("lost",s.lost);
        add(&t,",\"list\":[");
        for(uint32_t i=0,shown=0;i<n && i<SHOWN && t.left>ONE_DEVICE+REST+rest;i++) {
            aios_device_info info;aios_device_status now;
            if(aios_device_describe(d,id[i],&info)!=AIOS_OK || aios_device_get_status(d,id[i],&now)!=AIOS_OK)continue;
            add(&t,"%s{",shown++?",":"");
            quoted(&t,"name",info.name,sizeof(info.name));add(&t,",");
            quoted(&t,"backend",info.backend,sizeof(info.backend));sep=",";
            add(&t,",\"class\":\"%s\",\"state\":\"%s\",\"reason\":\"%s\",\"pressure\":\"%s\"",
                NAMED(classes,info.device_class),NAMED(states,now.state),NAMED(reasons,now.reason),
                pressure_name((aios_pressure)now.pressure));
            if(info.unified!=AIOS_SUPPORT_UNKNOWN)U("unified",info.unified==AIOS_SUPPORT_YES);
            /* What is below was measured then; the rest is known at any time. */
            const uint64_t at=now.sample.timestamp_ns;
            if(at)U("sample_age_ms",clock_ns>at?(clock_ns-at)/1000000:0);
            U("live",now.live);U("permitted",now.live && now.entitlement.permitted);
            U("operations",now.live?now.entitlement.operations:0);U("outstanding",now.outstanding);U("waiting",now.waiting);
            if(now.sample.known&AIOS_KNOWN_LOAD)U("load_permille",now.sample.load_permille);
            add(&t,",\"domains\":[");
            for(uint32_t k=0;k<info.domains;k++) {
                aios_domain which;aios_domain_status m;
                if(aios_device_domain(d,id[i],k,&which)!=AIOS_OK || aios_domain_get_status(d,which,&m)!=AIOS_OK)continue;
                add(&t,"%s{\"kind\":\"%s\"",k?",":"",NAMED(kinds,m.info.kind));
                if(m.info.known&AIOS_KNOWN_TOTAL)U("total_bytes",m.info.total_bytes);
                if(m.known&AIOS_KNOWN_AVAILABLE)U("available_bytes",m.available_bytes);
                U("budget_bytes",m.budget_bytes);U("allocated_bytes",m.committed_bytes);
                U("registered_bytes",m.registered_bytes);U("in_flight_bytes",m.in_flight_bytes);
                add(&t,"}");
            }
            add(&t,"]}");
        }
        add(&t,"]");
        CLOSE();
    }
    aios_devices_leave(authority);
    *out=t;
    return rc;
}

#define ONE_SESSION 460
static int all_off(const aios_breaker_status *b) {
    for(int i=0;i<AIOS_BREAKER_COUNT;i++)if(b[i].state!=AIOS_BREAKER_OFF)return 0;
    return 1;
}
/* Numbers that the system could not give are null, never zero. */
#define KNOWN(bit,name,value) do{if(q.known&(bit))U(name,value);else add(&t,"%s\"%s\":null",sep,name),sep=",";}while(0)
static int workloads(text *out,aios_workloads *w,size_t rest) {
    static const char *const states[]={"none","registered","admitted","starting","running","draining","stopping","clearing","ended","failed"};
    static const char *const causes[]={"none","completed","stopped","terminated","exit code","signal","memory","not started","not ready","overdue","unknown"};
    static const char *const charges[]={"none","held","pending","returned"};
    static const char *const links[]={"open","closed","hung up","truncated","bad length","short write","too slow","failed"};
    text t=*out;const char *sep=",";
    if(!w){ABSENT("workloads");*out=t;return AIOS_OK;}
    aios_workload id[SHOWN];uint32_t n=0;aios_workloads_stats s;
    int rc=aios_workloads_list(w,id,SHOWN,&n);
    if(rc==AIOS_OK)rc=aios_workloads_get_stats(w,&s);
    if(rc!=AIOS_OK)return rc;
    OPEN("workloads");
    U("count",n);U("capacity",s.capacity);U("active",s.active);U("reserved_bytes",s.reserved_bytes);U("used_bytes",s.drawn_bytes);
    U("reclaimed_bytes",s.reclaimed_bytes);U("overhead_bytes",s.overhead_bytes);
    U("starts",s.starts);U("ended",s.ended);U("failed",s.failed);U("refused",s.refusals);
    U("requests",s.requests);U("answers",s.answers);U("abandoned",s.abandoned);U("not_dispatched",s.dispatch_refusals);
    add(&t,",\"list\":[");
    for(uint32_t i=0,shown=0;i<n && i<SHOWN && t.left>ONE_WORKLOAD+REST+rest;i++) {
        aios_workload_snapshot q;
        if(aios_workload_get_snapshot(w,id[i],&q)!=AIOS_OK)continue;       /* retired since */
        add(&t,"%s{\"name\":\"%s\"",shown++?",":"",q.name);sep=",";
        U("slot",q.id.slot);U("generation",q.id.generation);
        add(&t,",\"state\":\"%s\",\"cause\":\"%s\",\"charge\":\"%s\"",NAMED(states,q.state),NAMED(causes,q.cause),NAMED(charges,q.charge));
        if(q.end==AIOS_END_NONE)ABSENT("code");else add(&t,",\"code\":%d",q.code);
        KNOWN(AIOS_WORKLOAD_KNOWS_PID,"pid",q.pid);
        U("may_admit",q.may_admit);U("may_dispatch",q.may_dispatch);U("publication",q.publication);
        U("reserved_bytes",q.reserved_bytes);U("used_bytes",q.drawn_bytes);U("reclaimed_bytes",q.reclaimed_bytes);
        KNOWN(AIOS_WORKLOAD_KNOWS_CEILING,"ceiling_bytes",q.ceiling_bytes);
        KNOWN(AIOS_WORKLOAD_KNOWS_CURRENT,"current_bytes",q.current_bytes);KNOWN(AIOS_WORKLOAD_KNOWS_PEAK,"peak_bytes",q.peak_bytes);
        KNOWN(AIOS_WORKLOAD_KNOWS_CACHED,"cached_bytes",q.cached_bytes);KNOWN(AIOS_WORKLOAD_KNOWS_RESIDENT,"resident_bytes",q.resident_bytes);
        KNOWN(AIOS_WORKLOAD_KNOWS_DECLARED,"declared_bytes",q.declared_bytes);KNOWN(AIOS_WORKLOAD_KNOWS_TASKS,"tasks",q.tasks);
        if(q.measured_ns)U("measured_age_ms",(q.now_ns-q.measured_ns)/1000000);else ABSENT("measured_age_ms");
        U("in_state_ms",(q.now_ns-q.since_ns)/1000000);
        U("memory_kills",q.memory_kills);U("frozen",q.frozen);U("overdue",q.overdue);U("outstanding",q.outstanding);
        uint64_t sent=0,received=0,later=0,expired=0;
        add(&t,",\"links\":[");
        for(uint32_t k=0;k<q.links;k++) {
            const aios_workload_link_status *l=&q.link[k];
            add(&t,"%s\"%s\"",k?",":"",NAMED(links,l->condition));
            sent+=l->sent;received+=l->received;later+=l->later;expired+=l->expired;
        }
        add(&t,"]");
        U("sent",sent);U("received",received);U("delayed",later);U("expired",expired);
        U("output_bytes",q.output_bytes[0]+q.output_bytes[1]);U("dropped_bytes",q.dropped_bytes[0]+q.dropped_bytes[1]);
        U("dropped_lines",q.dropped_lines[0]+q.dropped_lines[1]);
        add(&t,"}");
    }
    add(&t,"]");
    CLOSE();
    *out=t;
    return AIOS_OK;
}

/* The accounts of physical memory, only what is known, and the breakers. */
static int memory(text *out,aios_fms *f) {
    text t=*out;const char *sep=",";
    aios_physical p;aios_breaker_status b[AIOS_BREAKER_COUNT];
    int rc=f?aios_fms_get_physical(f,&p):AIOS_REFUSED;
    if(rc==AIOS_OK) {
        OPEN("physical");
        for(uint32_t i=0;i<AIOS_PHYSICAL_FIGURES;i++) {
            const aios_figure *g=&p.at[i];
            if(!g->source)continue;
            add(&t,"%s\"%s\":{\"bytes\":%llu,",sep,aios_physical_name(i),(unsigned long long)g->bytes);sep=",";
            if(g->uncertainty)add(&t,"\"uncertainty\":%llu,",(unsigned long long)g->uncertainty);
            add(&t,"\"source\":\"%s\"}",aios_figure_source_name(g->source));
        }
        if(p.swap_known){U("disk_swaps",p.disk_swaps);U("ram_swaps",p.ram_swaps);}
        if(p.stall_known){U("stall_some_x100",p.stall_some_x100);U("stall_full_x100",p.stall_full_x100);}
        CLOSE();
    } else if(rc==AIOS_REFUSED)ABSENT("physical");
    else return rc;
    if(f && aios_fms_get_breakers(f,b)==AIOS_OK && !all_off(b)) {
        OPEN("breakers");
        for(uint32_t i=0;i<AIOS_BREAKER_COUNT;i++) {
            OPEN(aios_breaker_name(i));
            add(&t,"\"state\":\"%s\"",aios_breaker_state_name(b[i].state));sep=",";
            U("value",b[i].value);U("trips",b[i].trips);U("transitions",b[i].transitions);U("refusals",b[i].refusals);
            CLOSE();
        }
        CLOSE();
    } else ABSENT("breakers");
    *out=t;
    return AIOS_OK;
}
/* Those most recently added are not always at the end: listed is what fits, in the order of
   their places, and count has them all. */
static int sessions(text *out,aios_authority *a) {
    text t=*out;const char *sep=",";
    aios_sessions *g=aios_sessions_visit(a);
    if(!g){ABSENT("sessions");*out=t;return AIOS_OK;}
    aios_sessions_stats s;
    int rc=aios_sessions_get_stats(g,&s,sizeof(s));
    if(rc==AIOS_OK) {
        OPEN("sessions");
        U("count",s.registered);U("capacity",s.capacity);U("links",s.links);U("resident",s.resident);U("dormant",s.dormant);
        OPEN("states");
        for(uint32_t i=AIOS_RESIDENCY_ACTIVE;i<AIOS_RESIDENCY_RETIRED;i++)U(aios_residency_name(i),s.in_state[i]);
        CLOSE();
        U("resident_bytes",s.resident_bytes);U("reclaimable_bytes",s.reclaimable_bytes);U("store_bytes",s.store_bytes);
        U("store_limit_bytes",s.store_limit_bytes);U("state_bytes",s.state_bytes);U("overhead_bytes",s.overhead_bytes);
        U("transitions",s.transitions);U("compressions",s.compressions);U("incompressible",s.incompressible);U("restorations",s.restorations);
        U("restore_failures",s.restore_failures);U("protected",s.refused_protected);U("no_room",s.refused_memory);U("reclaimed_bytes",s.reclaimed_bytes);
        U("stale",s.stale);U("full",s.capacity_refusals);
        add(&t,",\"list\":[");
        aios_session id[SHOWN];uint32_t n=0,cursor=0,shown=0;
        rc=aios_sessions_list(g,&cursor,id,SHOWN,&n);
        for(uint32_t i=0;i<n && rc==AIOS_OK && t.left>ONE_SESSION+REST;i++) {
            aios_session_view v;
            if(aios_session_get(g,id[i],&v,sizeof(v))!=AIOS_OK)continue;
            add(&t,"%s{",shown++?",":"");quoted(&t,"name",v.name,sizeof(v.name));sep=",";
            U("session",v.logical);
            add(&t,",\"kind\":\"%s\",\"state\":\"%s\"",aios_session_kind_name(v.kind),aios_residency_name(v.state));
            U("resident_bytes",v.resident_bytes);U("reclaimable_bytes",v.reclaimable_bytes);U("compressed_bytes",v.compressed_bytes);
            U("relevance_permille",v.relevance*1000/AIOS_RELEVANCE_ONE);U("protection",v.protection);U("capabilities",v.capabilities);
            U("untouched_ms",(v.now_ns-v.touched_ns)/1000000);
            add(&t,"}");
        }
        add(&t,"]");
        CLOSE();
    }
    aios_sessions_leave(a);
    *out=t;
    return rc;
}
/* What those three need at most, with one session listed. */
static size_t room_below(const aios_diagnostics_config *c) {
    aios_breaker_status b[AIOS_BREAKER_COUNT];size_t n=0;
    if(c->fms && aios_fms_get_breakers(c->fms,b)==AIOS_OK && !all_off(b))n=4400;
    if(aios_sessions_visit(c->authority)){aios_sessions_leave(c->authority);n+=1200+ONE_SESSION;}
    return n;
}

int aios_diagnostics_snapshot(aios_diagnostics *d,char *buffer,size_t capacity,size_t *length) {
    if(length)*length=0;
    if(!d || !buffer || !capacity || !length)return AIOS_INVALID;
    const aios_diagnostics_config *c=&d->config;
    text t={buffer,capacity,0};const char *sep="";
    uint64_t now=0;
    if(d->platform.monotonic_ns(d->platform.context,&now)!=0)return AIOS_INTERNAL;
    add(&t,"{\"format\":%d,\"name\":\"%s\"",AIOS_DIAGNOSTICS_FORMAT,d->name);sep=",";
    add(&t,",\"version\":\"%s\"",aios_version());
    U("pid",getpid());U("uptime_ms",(now-d->started_ns)/1000000);

    aios_entitlement e;aios_counters n;uint32_t executing;aios_lane_status l;
    int rc=aios_authority_snapshot(c->authority,&e,&n,&executing);
    if(rc==AIOS_OK)rc=aios_authority_lanes(c->authority,&l);
    if(rc!=AIOS_OK)return rc;
    OPEN("entitlement");
    int live=e.expires_ns>now;
    U("generation",e.generation);U("live",live);U("permitted",live && e.permitted);U("draining",!live || e.drain);
    U("lanes",live?e.lane_ceiling:0);U("contexts",live?e.resident_ceiling:0);U("batch",live?e.batch_ceiling:0);
    U("memory_ceiling_bytes",e.memory_ceiling_bytes);U("expires_in_ms",live?(e.expires_ns-now)/1000000:0);
    aios_fms_status f;aios_fms_demand want;
    if(c->fms && aios_fms_get_status(c->fms,&f)==AIOS_OK && aios_fms_get_demand(c->fms,&want)==AIOS_OK) {
        unsigned r=(unsigned)f.reason;
        add(&t,",\"reason\":\"%s\",\"pressure\":\"%s\"",NAMED(reasons,r),
            pressure_name(f.pressure));
        U("evaluations",f.evaluations);U("contractions",f.contractions);U("reclaim_bytes",want.reclaim_bytes);
    }
    CLOSE();
    OPEN("lanes");
    U("capacity",l.capacity);U("executing",l.executing);U("peak",l.peak);
    U("granted",n.acquisitions);U("retired",n.retirements);U("operations",n.operations);
    CLOSE();
    aios_admission_counters a;uint32_t resident;
    if(c->registry && aios_registry_count(c->registry,&resident)==AIOS_OK &&
       aios_registry_counters(c->registry,&a)==AIOS_OK) {
        OPEN("contexts");
        U("resident",resident);U("admitted",a.admissions);U("refused",a.refusals);U("retired",a.retirements);
        CLOSE();
    } else ABSENT("contexts");
    aios_pool_stats p;
    if(c->pool && aios_pool_get_stats(c->pool,&p)==AIOS_OK) {
        OPEN("pool");
        U("workers",p.workers);U("parked",p.workers_parked);U("running",p.running);U("ready",p.ready);
        U("held",p.held);U("deferred",p.deferred);U("accepted",p.accepted);U("completed",p.completed);
        U("failed",p.failed);U("cancelled",p.cancelled);U("runs",p.runs);U("scratch_blocks",p.scratch_total);
        CLOSE();
    } else ABSENT("pool");
    aios_async_stats s;
    if(c->async && aios_async_get_stats(c->async,&s)==AIOS_OK) {
        OPEN("requests");
        U("accepted",s.accepted);U("completed",s.completed);U("failed",s.failed);U("cancelled",s.cancelled);
        U("pending",s.pending);U("ready",s.ready);U("capacity",s.capacity);U("duplicates",s.duplicates);
        CLOSE();
    } else ABSENT("requests");
    if(c->ledger) {
        static const char *const names[]={"shared","private","scratch","metadata","communication","device","compressed"};
        aios_ledger_usage u;
        OPEN("accounts");
        for(unsigned i=0;i<=AIOS_MEMORY_CLASS_COUNT;i++) {
            aios_ledger_class k;unsigned id=i<AIOS_MEMORY_CLASS_COUNT?i:AIOS_MEMORY_ALL;
            rc=aios_ledger_get_class(c->ledger,id,&k);if(rc!=AIOS_OK)return rc;
            OPEN(i<AIOS_MEMORY_CLASS_COUNT?names[i]:"total");
            U("reserved",k.reserved);U("committed",k.committed);U("peak_reserved",k.peak_reserved);U("peak_committed",k.peak_committed);
            CLOSE();
        }
        rc=aios_ledger_get_usage(c->ledger,&u);if(rc!=AIOS_OK)return rc;
        U("limit_bytes",u.limit_bytes);U("budget_bytes",u.budget_bytes);U("refusals",u.refusals);
        CLOSE();
    } else ABSENT("accounts");
    aios_memory_stats m;
    if(c->memory && aios_memory_get_stats(c->memory,&m)==AIOS_OK) {
        OPEN("arena");
        U("capacity_bytes",m.capacity_bytes);U("allocated_bytes",m.allocated_bytes);U("free_bytes",m.free_bytes);
        U("largest_free_bytes",m.largest_free_bytes);U("peak_allocated_bytes",m.peak_allocated_bytes);
        U("blocks",m.blocks);U("allocations",m.allocations);U("releases",m.releases);
        U("internal_permille",m.internal_permille);U("external_permille",m.external_permille);
        U("refused",m.refused_entitlement+m.refused_budget+m.refused_space+m.refused_blocks);
        CLOSE();
    } else ABSENT("arena");
    aios_directory_stats r;
    if(c->resources && aios_directory_get_stats(c->resources,&r)==AIOS_OK) {
        OPEN("resources");
        U("count",r.resources);U("bytes",r.resource_bytes);U("references",r.references);U("created",r.created);
        U("destroyed",r.destroyed);U("acquired",r.acquired);U("released",r.released);
        CLOSE();
    } else ABSENT("resources");
    aios_exchange_stats x;
    if(c->exchange && aios_exchange_get_stats(c->exchange,&x)==AIOS_OK) {
        OPEN("messages");
        U("ports",x.ports);U("queued",x.messages_queued);U("accepted",x.messages_accepted);U("delivered",x.messages_delivered);
        U("discarded",x.messages_discarded);U("expired",x.messages_expired);U("refused",x.messages_refused);
        U("versions_published",x.versions_published);U("versions_retained",x.versions_retained);
        CLOSE();
    } else ABSENT("messages");
    static const char *const policies[]={"system","processors","cores","node"};
    const aios_placement *where=atomic_load(&d->placement);aios_placement_info w;
    if(where && aios_placement_describe(where,&w)==AIOS_OK) {
        OPEN("placement");
        add(&t,"\"policy\":\"%s\"",NAMED(policies,w.policy));sep=",";
        U("processors",w.processors);U("reserved",w.reserved_processors);U("placed",w.placed);U("not_placed",w.refused);
        if(w.node!=AIOS_TOPOLOGY_NONE)U("node",w.node);
        U("memory_bound",w.bound);
        CLOSE();
    } else ABSENT("placement");
    aios_workloads *others=aios_workloads_visit(c->authority);
    const size_t below=room_below(c);
    rc=devices(&t,c->authority,now,room_for(others)+below);
    if(rc==AIOS_OK)rc=workloads(&t,others,below);
    if(others)aios_workloads_leave(c->authority);
    if(rc==AIOS_OK)rc=memory(&t,c->fms);
    if(rc==AIOS_OK)rc=sessions(&t,c->authority);
    if(rc!=AIOS_OK)return AIOS_INTERNAL;
    aios_control_stats g;
    if(c->control && aios_control_get_stats(c->control,&g)==AIOS_OK) {
        OPEN("control");
        U("cycles",g.cycles);U("samples",g.samples);U("failures",g.failures);U("publications",g.publications);
        U("contractions",g.contractions);U("recoveries",g.recoveries);U("reclaim_requests",g.requests);
        U("last_publishing_ns",g.publishing.last_ns);U("max_reaction_ns",g.reaction.max_ns);
        add(&t,",\"phase\":\"%s\"",g.phase<sizeof(phases)/sizeof(phases[0])?phases[g.phase]:"unknown");
        CLOSE();
    } else ABSENT("control");
    add(&t,"}\n");
    if(t.full)return AIOS_NOMEM;
    *length=capacity-t.left;return AIOS_OK;
}
static int may_ask(int fd) {
    struct ucred who;socklen_t n=sizeof(who);
    return getsockopt(fd,SOL_SOCKET,SO_PEERCRED,&who,&n)==0 && (who.uid==geteuid() || who.uid==0);
}
static void *serve(void *user) {
    aios_diagnostics *d=user;
    char *buffer=malloc(AIOS_DIAGNOSTICS_MAX);
    struct pollfd p[2]={{d->listener,POLLIN,0},{d->wake[0],POLLIN,0}};
    for(;buffer;) {
        if(poll(p,2,-1)<0 && errno!=EINTR)break;
        if(p[1].revents)break;
        if(!(p[0].revents&POLLIN))continue;
        int fd=accept4(d->listener,NULL,NULL,SOCK_CLOEXEC);
        if(fd<0)continue;
        /* One answer, at most a second to take it; nothing is ever read. */
        struct timeval limit={1,0};size_t n,sent=0;
        (void)setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&limit,sizeof(limit));
        if(may_ask(fd) && aios_diagnostics_snapshot(d,buffer,AIOS_DIAGNOSTICS_MAX,&n)==AIOS_OK)
            while(sent<n) {
                ssize_t w=send(fd,buffer+sent,n-sent,MSG_NOSIGNAL);
                if(w<=0)break;
                sent+=(size_t)w;
            }
        (void)close(fd);
    }
    free(buffer);return NULL;
}
static int prepare(const char *directory) {
    struct stat s;
    if(mkdir(directory,0700)!=0 && errno!=EEXIST)return 0;
    return lstat(directory,&s)==0 && S_ISDIR(s.st_mode) && s.st_uid==geteuid() && !(s.st_mode&(S_IRWXG|S_IRWXO));
}
int aios_diagnostics_create(const aios_platform *platform,const aios_diagnostics_config *c,aios_diagnostics **out) {
    if(out)*out=NULL;
    if(!platform || !platform->monotonic_ns || !c || !out || !c->authority || !c->name)return AIOS_INVALID;
    size_t n=strlen(c->name);
    if(!n || n>32 || strspn(c->name,"abcdefghijklmnopqrstuvwxyz0123456789-")!=n)return AIOS_INVALID;
    aios_diagnostics *d=calloc(1,sizeof(*d));if(!d)return AIOS_NOMEM;
    d->platform=*platform;d->config=*c;memcpy(d->name,c->name,n);
    d->config.name=d->name;d->config.directory=NULL;
    d->listener=d->wake[0]=d->wake[1]=-1;
    char directory[sizeof(d->address.sun_path)];
    const char *base=c->directory?c->directory:getenv("XDG_RUNTIME_DIR");
    int rc=AIOS_REFUSED,length=base && *base=='/'?snprintf(directory,sizeof(directory),"%s%s",base,c->directory?"":"/aios"):-1;
    if(length<0 || (size_t)length>=sizeof(directory) || !prepare(directory))goto fail;
    d->address.sun_family=AF_UNIX;
    length=snprintf(d->address.sun_path,sizeof(d->address.sun_path),"%s/%s.%ld.sock",directory,d->name,(long)getpid());
    if(length<0 || (size_t)length>=sizeof(d->address.sun_path)){d->address.sun_path[0]=0;goto fail;}
    rc=AIOS_INTERNAL;
    if(d->platform.monotonic_ns(d->platform.context,&d->started_ns)!=0)goto fail;
    d->listener=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
    if(d->listener<0 || pipe2(d->wake,O_CLOEXEC)!=0)goto fail;
    /* Only a second diagnostics object of this process under the same name could be here,
       or the remains of a dead one that had our process id. */
    int probe=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
    if(probe>=0) {
        int alive=connect(probe,(struct sockaddr*)&d->address,sizeof(d->address))==0;
        (void)close(probe);
        if(alive){d->address.sun_path[0]=0;rc=AIOS_BUSY;goto fail;}
    }
    (void)unlink(d->address.sun_path);
    if(bind(d->listener,(struct sockaddr*)&d->address,sizeof(d->address))!=0){d->address.sun_path[0]=0;goto fail;}
    if(chmod(d->address.sun_path,0600)!=0 || listen(d->listener,8)!=0)goto fail;
    if(pthread_create(&d->thread,NULL,serve,d)!=0)goto fail;
    *out=d;return AIOS_OK;
fail:
    if(d->address.sun_path[0] && d->listener>=0)(void)unlink(d->address.sun_path);
    if(d->listener>=0)(void)close(d->listener);
    if(d->wake[0]>=0){(void)close(d->wake[0]);(void)close(d->wake[1]);}
    free(d);return rc;
}
int aios_diagnostics_destroy(aios_diagnostics *d) {
    if(!d)return AIOS_INVALID;
    (void)unlink(d->address.sun_path);
    (void)close(d->wake[1]);                    /* the thread sees the hang-up */
    int rc=pthread_join(d->thread,NULL);
    (void)close(d->wake[0]);(void)close(d->listener);
    free(d);return rc==0?AIOS_OK:AIOS_INTERNAL;
}
