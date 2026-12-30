/* What the session table, relevance, admission, compression and restoration cost, and whether they
 * hold under real pressure: another program takes memory of this computer, the breakers see it, sessions
 * become smaller, and come back when it is gone.
 *
 *   aios_sessions_bench [seconds N] [ballast MIB] [cycles N]
 *
 * The limits stand just below what is free at the start, so that a few hundred MiB are pressure and
 * the computer is never short of memory. Times contain one reading of the clock. */
#include "bench.h"
#include "aios/breaker.h"
#include "aios/session.h"
#include <pthread.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#define SECOND UINT64_C(1000000000)
#define N 1024u
static aios_platform platform;static aios_authority *authority;static aios_registry *registry;static aios_ledger *ledger;static aios_fms *fms;static aios_sessions *table;
static aios_breakers_config limits;

/* --- an application: a block of text, or none ----------------------------------------------- */
typedef struct {char *state;uint64_t bytes;uint32_t seed;int fail;} app;
static void fill(char *p,uint64_t n,uint32_t seed) {
    static const char *const word[]={"{\"title\":\"","window","\",\"count\":","position","session","memory","visible","],\"rows\":[","the ","page "," and "," of ","http://example.org/"};
    uint64_t x=seed*UINT64_C(0x9e3779b97f4a7c15)+1;
    for(uint64_t at=0;at<n;) {
        uint32_t r=(uint32_t)bench_draw(&x);char number[12];const char *w=word[r%13];
        if(r%5==0){(void)snprintf(number,sizeof(number),"%u",r>>12);w=number;}
        for(;*w && at<n;w++)p[at++]=*w;
    }
}
static char *room(uint64_t n) {
    void *p=mmap(NULL,n,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);MUST(p!=MAP_FAILED);return p;
}
static void make(app *a){a->state=room(a->bytes);fill(a->state,a->bytes,a->seed);}
static int whole(const app *a) {
    static char *same;static uint64_t size;
    if(size<a->bytes){free(same);size=a->bytes;same=malloc(size);MUST(same);}
    fill(same,a->bytes,a->seed);
    return a->state && !memcmp(same,a->state,a->bytes);
}
static int nothing(void *c,aios_session s,void *u){(void)c;(void)s;(void)u;return AIOS_OK;}
static int measure(void *c,aios_session s,void *u,uint64_t *r,uint64_t *g){app *a=u;(void)c;(void)s;*r=*g=a->state?a->bytes:0;return AIOS_OK;}
static int view(void *c,aios_session s,void *u,const void **p,uint64_t *n){app *a=u;(void)c;(void)s;*p=a->state;*n=a->bytes;return a->state?AIOS_OK:AIOS_REFUSED;}
static int release(void *c,aios_session s,void *u){app *a=u;(void)c;(void)s;MUST(munmap(a->state,a->bytes)==0);a->state=NULL;return AIOS_OK;}
static int restore(void *c,aios_session s,void *u,const void *p,uint64_t n) {
    app *a=u;(void)c;(void)s;
    if(a->fail){a->fail--;return AIOS_REFUSED;}
    MUST(n==a->bytes);a->state=room(n);memcpy(a->state,p,n);return AIOS_OK;
}

/* --- this computer ------------------------------------------------------------------------------- */
static uint64_t field(const char *file,const char *name) {
    char line[256];uint64_t v=0;const size_t n=strlen(name);FILE *f=fopen(file,"r");if(!f)return 0;
    while(fgets(line,sizeof(line),f))if(!strncmp(line,name,n)){v=strtoull(line+n,NULL,10);break;}
    fclose(f);return v;
}
static uint64_t available(void){return field("/proc/meminfo","MemAvailable:")*1024;}
/* Linux keeps freed pages in a list for each processor, hundreds of MiB after much was given back at once,
   and takes a page out of the count of free ones for as long as it is there. They are free all the same. */
static uint64_t listed(void) {
    char line[256];uint64_t pages=0;FILE *f=fopen("/proc/zoneinfo","r");if(!f)return 0;
    while(fgets(line,sizeof(line),f)){const char *at=line+strspn(line," ");if(!strncmp(at,"count:",6))pages+=strtoull(at+6,NULL,10);}
    fclose(f);return pages*(uint64_t)sysconf(_SC_PAGESIZE);
}
static uint64_t resident(void){return field("/proc/self/status","VmRSS:")*1024;}
static uint64_t swap_used(void){return (field("/proc/meminfo","SwapTotal:")-field("/proc/meminfo","SwapFree:"))*1024;}
static uint64_t tick(void) {
    aios_resource_sample s;memset(&s,0,sizeof(s));aios_entitlement e;
    s.available_bytes=available();s.timestamp_ns=ns();s.valid_until_ns=s.timestamp_ns+10*SECOND;s.capacity_cores=4;s.pressure=AIOS_PRESSURE_NORMAL;s.quality=AIOS_SAMPLE_FRESH;
    OK(aios_fms_tick(fms,&s,NULL,ns(),&e));
    return s.available_bytes;
}
static aios_ledger_class all(void){aios_ledger_class c;OK(aios_ledger_get_class(ledger,AIOS_MEMORY_ALL,&c));return c;}
static aios_sessions_stats stats(void){aios_sessions_stats s;OK(aios_sessions_get_stats(table,&s,sizeof(s)));return s;}

/* span: how far below what is free now the first limit is. */
static void place_limits(uint64_t span) {
    const uint64_t free_now=available(),soft=free_now-span;MUST(free_now>span*4);
    OK(aios_breakers_defaults(&limits,sizeof(limits),field("/proc/meminfo","MemTotal:")*1024,0));
#define LIMIT(which,at) limits.limit[which].trip_bytes=(at);limits.limit[which].clear_bytes=(at)+span/8;limits.limit[which].min_open_ns=SECOND/5;limits.limit[which].recovery_samples=2
    LIMIT(AIOS_BREAKER_SOFT,soft);LIMIT(AIOS_BREAKER_HARD,soft-span/4);LIMIT(AIOS_BREAKER_EMERGENCY,soft-span);LIMIT(AIOS_BREAKER_COMPRESSION,soft-span+span/8);
    LIMIT(AIOS_BREAKER_ADMISSION,span/4);LIMIT(AIOS_BREAKER_RESTORATION,span/8);limits.limit[AIOS_BREAKER_UNMANAGED].trip_bytes=limits.limit[AIOS_BREAKER_UNMANAGED].clear_bytes=0;
    OK(aios_fms_set_breakers(fms,&limits));
}
static void set_up(uint64_t span,const aios_sessions_config *c) {
    OK(aios_posix_platform(&platform));OK(aios_authority_create_lanes(&platform,1,&authority));
    OK(aios_registry_create(&platform,4,&registry));OK(aios_registry_bind(registry,authority));
    OK(aios_ledger_create(&platform,N*2,UINT64_C(1)<<40,&ledger));OK(aios_ledger_bind(ledger,authority));
    aios_fms_config f={{UINT64_C(1)<<40,64*MIB,4096,65536,4,1,1,0.0,1.0,1},10*SECOND,0,0};
    OK(aios_fms_create(&f,authority,&fms));
    place_limits(span);
    const aios_session_contract k={sizeof(k),0,NULL,nothing,nothing,nothing,measure,view,release,restore};
    OK(aios_sessions_create(&platform,c,&k,NULL,fms,&table));
    (void)tick();(void)tick();
}
static void shut(void) {
    OK(aios_sessions_destroy(table));OK(aios_fms_destroy(fms));
    aios_ledger_class c=all();MUST(!c.reserved && !c.committed);
    OK(aios_ledger_destroy(ledger));OK(aios_registry_destroy(registry));OK(aios_authority_close(authority));OK(aios_authority_destroy(authority));
}
static aios_session add(app *a,uint32_t kind) {
    aios_session_spec q;memset(&q,0,sizeof(q));q.size=sizeof(q);q.kind=kind;q.name="made up";q.user=a;q.flags=AIOS_SESSION_AUTHORIZED;
    q.capabilities=a?AIOS_SESSION_CAN_QUIESCE|AIOS_SESSION_CAN_COMPACT|AIOS_SESSION_CAN_COMPRESS:0;
    aios_session s;OK(aios_session_add(table,&q,&s));
    if(a)OK(aios_session_set_memory(table,s,a->bytes,a->bytes,0));
    return s;
}

/* --- what each call costs ------------------------------------------------------------------------ */
#define TIMED(name,count,...) do {const uint32_t n_=(count);uint64_t *t_=malloc(n_*sizeof(*t_));MUST(t_); \
    for(uint32_t i=0;i<n_;i++){const uint64_t b_=ns();__VA_ARGS__;t_[i]=ns()-b_;} distribution(name,t_,n_);free(t_);} while(0)
static void calls(uint32_t cycles) {
    aios_sessions_config c;OK(aios_sessions_defaults(&c,sizeof(c)));
    const uint64_t before=resident();
    set_up(512*MIB,&c);
    static aios_session s[N];static uint64_t logical[N];uint64_t seed=7;aios_session_link l,*bond=calloc(c.links,sizeof(*bond));uint32_t links=0;MUST(bond);
    TIMED("add",N,s[i]=add(NULL,i%16?AIOS_SESSION_WINDOW:AIOS_SESSION_APPLICATION));
    for(uint32_t i=0;i<N;i++) {
        aios_session_view v;OK(aios_session_get(table,s[i],&v,sizeof(v)));logical[i]=v.logical;
        if(i%16){OK(aios_session_relate(table,s[i-i%16],AIOS_BOND_OWNS,s[i],&bond[links]));links++;}
    }
    while(links<c.links)if(aios_session_relate(table,s[bench_draw(&seed)%N],(aios_session_bond)(AIOS_BOND_DEPENDS+bench_draw(&seed)%6),s[bench_draw(&seed)%N],&bond[links])==AIOS_OK)links++;
    aios_session none;aios_session_spec q;memset(&q,0,sizeof(q));q.size=sizeof(q);q.kind=AIOS_SESSION_WINDOW;q.name="one more";
    MUST(aios_session_add(table,&q,&none)==AIOS_NOMEM && aios_session_relate(table,s[1],AIOS_BOND_DEPENDS,s[2],&l)!=AIOS_OK);
    aios_sessions_stats z=stats();
    metric("table","fixed_bytes",(double)z.overhead_bytes);metric("table","node_bytes",(double)z.bytes_per_session);metric("table","edge_bytes",(double)z.bytes_per_link);
    metric("table","descriptor_bytes",(double)z.bytes_per_descriptor);metric("table","nodes",(double)z.registered);metric("table","edges",(double)z.links);
    metric("table","resident_bytes",(double)(resident()-before));
    TIMED("clock",100000,(void)0);
    TIMED("find",100000,OK(aios_session_find(table,logical[(i*7919u)%N],&none)));
    aios_session_view v;TIMED("get",100000,OK(aios_session_get(table,s[(i*7919u)%N],&v,sizeof(v))));
    aios_session near_[64];uint32_t n;TIMED("reach_64",10000,{const int rc=aios_session_reach(table,s[(i*7919u)%N],0,0,near_,64,&n);MUST(rc==AIOS_OK || rc==AIOS_BUSY);});
    uint32_t sum=0;const uint64_t r0=ns();for(uint32_t i=0;i<10000000;i++)sum+=aios_relevance_after(65536,(uint64_t)i*1000003,600*SECOND);
    metric("relevance","one_ns",(double)(ns()-r0)/1e7);MUST(sum);
    TIMED("touched",100000,OK(aios_session_touched(table,s[(i*7919u)%N],AIOS_TOUCH_INPUT)));
    aios_session_candidate best[16];TIMED("rank_1024",2000,OK(aios_sessions_rank(table,best,16,&n)));
    /* Admission: decided, reserved, committed, given back. */
    aios_ledger_class held=all();uint64_t *t=malloc(cycles*sizeof(*t));MUST(t);uint32_t refused=0;
    for(uint32_t i=0;i<cycles;i++) {
        if(i%64==0)(void)tick();
        aios_reservation r;const uint64_t bytes=(1+bench_draw(&seed)%64)*MIB;
        const uint64_t b=ns();const int rc=aios_fms_claim(fms,AIOS_BREAKER_ADMISSION,AIOS_MEMORY_RUNTIME_METADATA,i%16==15?UINT64_C(1)<<38:bytes,&r);t[i]=ns()-b;
        if(rc==AIOS_REFUSED){refused++;continue;}
        OK(rc);OK(aios_ledger_commit(ledger,&r));OK(aios_ledger_release(ledger,&r));
    }
    distribution("admission",t,cycles);free(t);
    aios_ledger_class now=all();MUST(now.committed==held.committed && now.reserved==held.reserved && refused>=cycles/16);
    metric("admission","cycles",cycles);metric("admission","refused",refused);
    /* What something active needs does not go before it, and here they need each other in circles. */
    MUST(links==c.links);for(uint32_t i=0;i<links;i++)OK(aios_session_unrelate(table,bond[i]));
    for(uint32_t i=0;i<N;i++)OK(aios_session_retire(table,s[i]));
    aios_session_view w;for(uint32_t i=0;i<N;i++)MUST(aios_session_get(table,s[i],&w,sizeof(w))==AIOS_STALE);
    free(bond);shut();
}
static void states(uint64_t bytes,uint32_t rounds,const char *name) {
    aios_sessions_config c;OK(aios_sessions_defaults(&c,sizeof(c)));c.min_residency_ns=1;c.restore_interval_ns=1;c.object_bytes=2*MIB;
    set_up(512*MIB,&c);
    app a={NULL,bytes,11,0};make(&a);aios_session s=add(&a,AIOS_SESSION_INSTANCE);
    uint64_t *down=malloc(rounds*sizeof(*down)),*up=malloc(rounds*sizeof(*up));MUST(down && up);aios_session_view v;char what[64];
    for(uint32_t i=0;i<rounds;i++) {
        if(i%16==0)(void)tick();
        uint64_t b=ns();OK(aios_session_shrink(table,s,AIOS_RESIDENCY_COMPRESSED,NULL));down[i]=ns()-b;
        MUST(!a.state);
        if(i%10==0) {                      /* fails: the compressed copy stays, and serves the next time */
            a.fail=1;MUST(aios_session_wake(table,s)!=AIOS_OK && !a.state);
            OK(aios_session_get(table,s,&v,sizeof(v)));MUST(v.state==AIOS_RESIDENCY_COMPRESSED);
        }
        b=ns();OK(aios_session_wake(table,s));up[i]=ns()-b;
        if(i%50==0)MUST(whole(&a));
    }
    MUST(whole(&a));OK(aios_session_shrink(table,s,AIOS_RESIDENCY_COMPRESSED,NULL));OK(aios_session_get(table,s,&v,sizeof(v)));
    aios_sessions_stats z=stats();
    (void)snprintf(what,sizeof(what),"compress_%s",name);distribution(what,down,rounds);metric(what,"ratio",(double)v.state_bytes/(double)v.compressed_bytes);metric(what,"peak_bytes",(double)z.peak_scratch_bytes);
    (void)snprintf(what,sizeof(what),"restore_%s",name);distribution(what,up,rounds);metric(what,"peak_bytes",(double)z.peak_restore_bytes);metric(what,"rounds",rounds);
    free(down);free(up);OK(aios_session_retire(table,s));shut();
}

/* --- under pressure ----------------------------------------------------------------------------- */
/* Another program, of which nobody here knows: it takes memory, and gives it back, when told to. */
static int to_other[2],from_other[2];static pid_t other;
static void other_begin(uint64_t ballast,uint64_t step) {
    MUST(pipe(to_other)==0 && pipe(from_other)==0);(void)fflush(stdout);other=fork();MUST(other>=0);
    if(other)return;
    (void)close(to_other[1]);char *p=NULL,c;uint64_t have=0;
    while(read(to_other[0],&c,1)==1) {
        if(c=='+'){if(!p)p=room(ballast);if(have<ballast){memset(p+have,1,step);have+=step;}}
        else {if(p)MUST(munmap(p,ballast)==0);p=NULL;have=0;}
        if(write(from_other[1],&c,1)!=1)break;
    }
    _exit(0);
}
static void other_does(char c){MUST(write(to_other[1],&c,1)==1 && read(from_other[0],&c,1)==1);}
static void other_ends(void){(void)close(to_other[1]);int st;MUST(waitpid(other,&st,0)==other && WIFEXITED(st) && !WEXITSTATUS(st));}
#define MANY 192u
static atomic_int ending;static uint64_t *felt;static atomic_uint feels;static uint32_t most_felt;
/* Somebody at the keyboard: one session, 100 times a second, wants to be seen at once. */
static void *person(void *arg) {
    const aios_session *s=arg;aios_session_view v;
    while(!atomic_load(&ending)) {
        const uint64_t b=ns();OK(aios_session_touched(table,*s,AIOS_TOUCH_INPUT));OK(aios_session_get(table,*s,&v,sizeof(v)));
        const uint32_t i=atomic_load(&feels);if(i<most_felt){felt[i]=ns()-b;atomic_store(&feels,i+1);}
        MUST(v.state<=AIOS_RESIDENCY_IDLE);
        pause_ns(SECOND/100);
    }
    return NULL;
}
/* Everybody comes back, as fast as the breakers allow. */
static uint32_t everybody_back(const aios_session *s,uint32_t most) {
    uint32_t left=MANY,woken=0;
    for(uint32_t tries=0;left && tries<most;tries++) {
        (void)tick();left=0;
        for(uint32_t i=0;i<MANY;i++){int rc=aios_session_wake(table,s[i]);MUST(rc==AIOS_OK || rc==AIOS_REFUSED || rc==AIOS_BUSY);if(rc==AIOS_OK)woken++;else left++;}
        if(left)pause_ns(SECOND/50);
    }
    return woken;
}
static int endure(uint64_t seconds,uint64_t ballast) {
    aios_sessions_config c;OK(aios_sessions_defaults(&c,sizeof(c)));
    c.half_life_ns=SECOND/4;c.min_residency_ns=SECOND/10;c.restore_interval_ns=SECOND/100;c.object_bytes=4*MIB;c.store_bytes=MANY*2*MIB;
    static app a[MANY+1];static aios_session s[MANY+1];
    const uint64_t step=ballast/16;other_begin(ballast,step);
    for(uint32_t i=0;i<=MANY;i++){a[i]=(app){NULL,i==MANY?64*1024:2*MIB,i+1,0};make(&a[i]);}
    const uint64_t with=available(),swapped=swap_used(),wrote=field("/proc/self/io","write_bytes:");
    set_up(ballast*7/16,&c);         /* so that what the sessions give back is not enough */
    for(uint32_t i=0;i<=MANY;i++)s[i]=add(&a[i],AIOS_SESSION_INSTANCE);
    OK(aios_session_focus(table,s[MANY]));
    most_felt=(uint32_t)seconds*120+100;felt=calloc(most_felt,sizeof(*felt));MUST(felt);
    pthread_t p;MUST(pthread_create(&p,NULL,person,&s[MANY])==0);
    const uint64_t end=ns()+seconds*SECOND;uint64_t given=0,least=with,least_free=with,most_listed=0,first_ledger=all().committed;
    uint32_t waves=0,woken=0,refusals=0,saved=0;uint64_t weighed=0,seed=3,rss_high=0,rss_low=UINT64_MAX,settled=0;
    /* Waves: ballast grows until the hard breaker is open, stays a moment, and goes. */
    while(ns()<end) {
        weighed=0;waves++;const uint64_t rss=resident();if(rss>rss_high)rss_high=rss;
        for(uint32_t k=0;k<40 && ns()<end;k++) {
            aios_breaker_status b[AIOS_BREAKER_COUNT];uint64_t free_=tick();OK(aios_fms_get_breakers(fms,b));
            const uint64_t aside=listed();if(aside>most_listed)most_listed=aside;
            if(free_<least)least=free_;
            if(free_+aside<least_free)least_free=free_+aside;
            if(b[AIOS_BREAKER_SOFT].state!=AIOS_BREAKER_CLOSED) {
                const uint64_t had=resident();aios_reclaim_result g;
                OK(aios_sessions_reclaim(table,64*MIB,48,AIOS_RESIDENCY_COMPRESSED,&g));given+=g.reclaimed_bytes;
                const uint64_t has=resident();if(had>has)settled+=had-has;
            }
            aios_reservation r;
            if(b[AIOS_BREAKER_HARD].state==AIOS_BREAKER_OPEN){MUST(aios_fms_claim(fms,AIOS_BREAKER_ADMISSION,AIOS_MEMORY_RUNTIME_METADATA,MIB,&r)==AIOS_REFUSED);refusals++;}
            else if(weighed<ballast){other_does('+');weighed+=step;}
            if(k%8==7){uint32_t i=(uint32_t)bench_draw(&seed)%MANY;int rc=aios_session_wake(table,s[i]);MUST(rc==AIOS_OK || rc==AIOS_REFUSED || rc==AIOS_BUSY);if(rc==AIOS_OK)woken++;}
            pause_ns(SECOND/50);
        }
        aios_sessions_stats z=stats();if(z.objects>saved)saved=z.objects;
        const uint64_t low=resident();if(low<rss_low)rss_low=low;
        other_does('-');
        woken+=everybody_back(s,200);
    }
    atomic_store(&ending,1);MUST(pthread_join(p,NULL)==0);other_ends();
    /* Other programs may have taken memory meanwhile, and then not everybody was let in: the limits
       of the beginning say nothing any more. With new ones all come back, and as they were. */
    aios_breaker_status b[AIOS_BREAKER_COUNT];OK(aios_fms_get_breakers(fms,b));
    const uint64_t kept=limits.limit[AIOS_BREAKER_EMERGENCY].trip_bytes;
    place_limits(ballast*7/16);woken+=everybody_back(s,1000);
    for(uint32_t i=0;i<=MANY;i++)MUST(whole(&a[i]));
    aios_sessions_stats z=stats();uint64_t moved=0;
    for(int i=0;i<AIOS_BREAKER_COUNT;i++)moved+=b[i].transitions;
    metric("pressure","waves",waves);metric("pressure","breaker_transitions",(double)moved);metric("pressure","admissions_refused",refusals);
    metric("pressure","emergency_trips",(double)b[AIOS_BREAKER_EMERGENCY].trips);
    metric("pressure","least_available_above_emergency_mib",((double)least-(double)kept)/MIB);
    metric("pressure","least_free_above_emergency_mib",((double)least_free-(double)kept)/MIB);metric("pressure","most_listed_mib",(double)most_listed/MIB);
    metric("pressure","reclaimed_told_mib",(double)given/MIB);metric("pressure","reclaimed_resident_mib",(double)settled/MIB);
    metric("pressure","resident_high_mib",(double)rss_high/MIB);metric("pressure","resident_low_mib",(double)rss_low/MIB);
    metric("pressure","compressed_at_once",saved);metric("pressure","woken",woken);metric("pressure","transitions",(double)z.transitions);
    metric("pressure","compressions",(double)z.compressions);metric("pressure","restorations",(double)z.restorations);
    distribution("person",felt,atomic_load(&feels));free(felt);
    MUST(waves && z.compressions && z.restorations && settled);
    MUST(all().committed==first_ledger && !z.objects && !z.store_bytes);         /* as at the beginning */
    /* What was free never came near the last limit. The breaker knows only what the kernel counts:
       it has opened if that was below its limit, and not otherwise. */
    MUST(least_free>kept && (b[AIOS_BREAKER_EMERGENCY].trips!=0)==(least<kept));
    MUST(swap_used()==swapped && field("/proc/self/io","write_bytes:")==wrote);
    for(uint32_t i=0;i<=MANY;i++){OK(aios_session_retire(table,s[i]));MUST(munmap(a[i].state,a[i].bytes)==0);}
    shut();
    metric("pressure","storage_written_bytes",(double)(field("/proc/self/io","write_bytes:")-wrote));
    return refusals!=0;
}
int main(int n,char **a) {
    uint64_t seconds=10,ballast=768;uint32_t cycles=10000;
    for(int i=1;i+1<n;i+=2) {
        const uint64_t v=strtoull(a[i+1],NULL,10);
        if(!strcmp(a[i],"seconds"))seconds=v;else if(!strcmp(a[i],"ballast"))ballast=v;else if(!strcmp(a[i],"cycles"))cycles=(uint32_t)v;
        else {fprintf(stderr,"usage: %s [seconds N] [ballast MIB] [cycles N]\n",a[0]);return 2;}
    }
    if(!seconds || seconds>86400 || ballast<128 || ballast>4096 || cycles<16){fprintf(stderr,"out of range\n");return 2;}
    if(available()<4*ballast*MIB){printf("RESULT=NOT_TESTED: too little memory is free for a ballast of %" PRIu64 " MiB\n",ballast);return 77;}
    calls(cycles);states(64*1024,1000,"64k");states(MIB,200,"1m");
    if(!endure(seconds,ballast*MIB)){printf("RESULT=NOT_TESTED: other programs gave back so much meanwhile that the hard limit was never reached\n");return 77;}
    printf("SUITE=sessions_bench RESULT=PASS\n");
    return 0;
}
