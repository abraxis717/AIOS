/* A local service with its peers: the documented client, peers that speak the protocol
 * by hand and badly, slow ones, ones that vanish, and the runtime behind it losing and
 * regaining its capacity. */
#define _GNU_SOURCE
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "aios/service.h"
#include "wire.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define LIMIT RIG_LIMIT_NS
#define MESSAGE 8192u
enum {ECHO=1,FAIL=2,STREAM=3,HOLD=4,PARK=5,COUNT=6};
static char home[]="/tmp/aios-services-XXXXXX",sockets[64];
static rig g;
static aios_service *service;
typedef struct {
    atomic_uint connected,disconnected,ended[5],holding,parked,freed;
    atomic_int turn_away,open;aios_request last;aios_peer peer;
} observations;
static observations seen;
static pthread_mutex_t last_lock=PTHREAD_MUTEX_INITIALIZER;

/* --- the application behind the service ------------------------------------- */
typedef struct {atomic_uint_fast64_t calls;} own;                 /* of a connection, in its context */
typedef struct {uint64_t sent;} progress;             /* of a call */
static unsigned char byte_at(uint64_t i){return (unsigned char)(i*31+(i>>8));}
static int serve(void *user,aios_call *q,aios_lane_view *v) {
    aios_call_info c;(void)user;
    MUST(aios_call_describe(q,&c)==AIOS_OK && v->context.slot==c.context.slot);
    const unsigned char *data=c.data;
    if(c.operation==ECHO) {
        uint32_t piece;MUST(aios_call_piece_bytes(q,&piece)==AIOS_OK);
        MUST(aios_call_answer(q,0,data,(size_t)piece+1)==AIOS_INVALID);
        for(uint32_t at=0;at<c.bytes || !at;at+=piece) {
            uint32_t n=c.bytes-at<piece?c.bytes-at:piece;
            int rc=aios_call_answer(q,at/piece,data+at,n);
            if(rc==AIOS_STALE)return -2;
            if(rc==AIOS_BUSY){MUST(!at);return AIOS_TASK_DEFER;}
        }
        return AIOS_TASK_DONE;
    }
    if(c.operation==FAIL)return -42;
    if(c.operation==STREAM) {
        progress *p=c.state;
        if(!p){p=calloc(1,sizeof(*p));MUST(p && aios_call_set_state(q,p)==AIOS_OK);}
        uint64_t all;if(c.bytes!=8)return -4;
        memcpy(&all,data,8);
        unsigned char m[4096];
        while(p->sent<all) {
            size_t n=all-p->sent<sizeof(m)?(size_t)(all-p->sent):sizeof(m);
            for(size_t i=0;i<n;i++)m[i]=byte_at(p->sent+i);
            int rc=aios_call_answer(q,0,m,n);
            if(rc==AIOS_BUSY)return AIOS_TASK_DEFER;
            if(rc!=AIOS_OK)return -3;
            p->sent+=n;
        }
        return AIOS_TASK_DONE;
    }
    if(c.operation==HOLD) {
        atomic_fetch_add(&seen.holding,1);
        AWAIT(aios_lane_cancel_requested(v) || atomic_load(&seen.open));
        return atomic_load(&seen.open)?AIOS_TASK_DONE:-5;
    }
    if(c.operation==PARK) {
        if(v->attempt>1)return AIOS_TASK_DONE;
        MUST(pthread_mutex_lock(&last_lock)==0);seen.last=c.request;MUST(pthread_mutex_unlock(&last_lock)==0);
        atomic_fetch_add(&seen.parked,1);
        return AIOS_TASK_DEFER;
    }
    void *state;MUST(aios_context_get_state(g.authority,c.context,&state)==AIOS_OK && state);
    uint64_t n=atomic_fetch_add(&((own*)state)->calls,1)+1;
    return aios_call_answer(q,7,&n,sizeof(n));
}
static int connected(void *user,const aios_peer *p,aios_drone context) {
    MUST(user==&seen && p->uid==geteuid() && p->connection);
    if(atomic_load(&seen.turn_away))return AIOS_FOREIGN;
    seen.peer=*p;
    own *o=calloc(1,sizeof(*o));
    MUST(o && aios_context_set_state(g.authority,context,o)==AIOS_OK);
    atomic_fetch_add(&seen.connected,1);
    return AIOS_OK;
}
static void ended(void *user,const aios_call_info *c,uint32_t outcome) {
    (void)user;MUST(outcome<4);
    if(c->state){free(c->state);atomic_fetch_add(&seen.freed,1);}
    atomic_fetch_add(&seen.ended[outcome],1);
}
static void disconnected(void *user,const aios_peer *p,aios_drone context) {
    void *state;(void)user;(void)p;
    MUST(aios_context_get_state(g.authority,context,&state)==AIOS_OK && state);
    free(state);atomic_fetch_add(&seen.disconnected,1);
}
static void open_runtime(uint32_t lanes) {
    rig_config c={.lanes=lanes,.contexts=0,.memory={16*MIB,256,0},.directory={8,8}};
    c.pool.queue_capacity=8;c.pool.deferrable_capacity=256;c.pool.scratch_bytes=0;
    atomic_store(&rig_live_clock,1);
    /* A context of the application itself: without one there is nothing to grant lanes for. */
    c.contexts=lanes;
    rig_open(&g,&c);rig_capacity(&g,lanes);
}
static aios_instance_parts parts(void) {
    aios_instance_parts p;memset(&p,0,sizeof(p));
    p.platform=&g.platform;p.threads=&g.ops;p.authority=g.authority;p.memory=g.memory;p.fms=g.fms;p.pool=g.pool;
    return p;
}
static aios_service_config usual(void) {
    aios_service_config c;memset(&c,0,sizeof(c));
    c.name="test";c.title="A service for tests";c.directory=sockets;c.capabilities=0x8001;
    c.connections=4;c.calls=4;c.message_bytes=MESSAGE;c.private_bytes=4096;
    c.serve=serve;c.connected=connected;c.ended=ended;c.disconnected=disconnected;c.user=&seen;
    return c;
}
static void offer(const aios_service_config *c) {
    memset(&seen,0,sizeof(seen));
    aios_instance_parts p=parts();
    CHECK(aios_service_create(&p,c,&service)==AIOS_OK && service);
}
static aios_service_stats stats(void) {
    aios_service_stats s;aios_service_state x;
    MUST(aios_service_get_stats(service,&s)==AIOS_OK && aios_service_get_state(service,&x)==AIOS_OK);
    return s;
}
static void withdraw(int cancel) {
    aios_service_state x;
    MUST(aios_service_close(service,cancel,LIMIT)==AIOS_OK);service=NULL;(void)x;
    CHECK(atomic_load(&seen.connected)==atomic_load(&seen.disconnected));
}

/* --- the documented client ------------------------------------------------------ */
static aios_client *connect_to(const char *name) {
    aios_client *k;char why[200];
    int rc=aios_client_connect(&(aios_client_config){.service=name,.directory=sockets,.timeout_ns=LIMIT},&k,why,sizeof(why));
    if(rc!=AIOS_OK)fprintf(stderr,"%s\n",why);
    MUST(rc==AIOS_OK);return k;
}
static int no_connection(const char *name,const char *says) {
    aios_client *k=(aios_client*)1;char why[200];
    int rc=aios_client_connect(&(aios_client_config){.service=name,.directory=sockets,.timeout_ns=LIMIT},&k,why,sizeof(why));
    MUST(rc!=AIOS_OK && !k && strstr(why,says));
    return rc;
}
static uint64_t call(aios_client *k,uint32_t operation,const void *data,size_t n) {
    uint64_t id;MUST(aios_client_call(k,operation,data,n,LIMIT,&id)==AIOS_OK && id);return id;
}
static aios_client_event next(aios_client *k) {
    aios_client_event e;MUST(aios_client_next(k,LIMIT,&e)==AIOS_OK);return e;
}
static void ends(aios_client *k,uint64_t id,uint32_t outcome,int code) {
    aios_client_event e=next(k);
    MUST(e.type==AIOS_CLIENT_END && e.id==id && e.outcome==outcome && e.code==code);
}
static void echo(aios_client *k,uint32_t n,uint32_t piece) {
    static _Thread_local unsigned char m[MESSAGE];
    for(uint32_t i=0;i<n;i++)m[i]=(unsigned char)(i*7+n);
    uint64_t id=call(k,ECHO,m,n);
    for(uint32_t at=0;at<n || !at;at+=piece) {
        aios_client_event e=next(k);
        MUST(e.type==AIOS_CLIENT_PIECE && e.id==id && e.kind==at/piece && e.bytes==(n-at<piece?n-at:piece) && (!e.bytes || !memcmp(e.data,m+at,e.bytes)));
    }
    ends(k,id,AIOS_CALL_DONE,0);
}
static unsigned descriptors(void) {
    DIR *d=opendir("/proc/self/fd");unsigned n=0;MUST(d);
    while(readdir(d))n++;
    (void)closedir(d);return n;
}

static void ordinary(void) {
    aios_service_config c=usual();aios_instance_parts p=parts();
    aios_service *other=(aios_service*)1;
    CHECK(aios_service_create(NULL,&c,&other)==AIOS_INVALID && !other && aios_service_create(&p,NULL,&other)==AIOS_INVALID);
    static const char *const names[]={"","Test","a/b","..","a b","abcdefghijklmnopqrstuvwxyz0123456"};
    for(int i=0;i<6;i++){c.name=names[i];CHECK(aios_service_create(&p,&c,&other)==AIOS_INVALID);}
    c=usual();c.serve=NULL;CHECK(aios_service_create(&p,&c,&other)==AIOS_INVALID);
    c=usual();c.answer_bytes=MESSAGE;CHECK(aios_service_create(&p,&c,&other)==AIOS_INVALID);
    c=usual();c.connections=257;CHECK(aios_service_create(&p,&c,&other)==AIOS_INVALID);
    c=usual();c.message_bytes=AIOS_SERVICE_MESSAGE_MAX;CHECK(aios_service_create(&p,&c,&other)==AIOS_NOMEM && !other);
    c=usual();c.directory="relative";CHECK(aios_service_create(&p,&c,&other)==AIOS_REFUSED);
    c=usual();c.directory="/proc/nothing";CHECK(aios_service_create(&p,&c,&other)==AIOS_REFUSED);
    CHECK(no_connection("test","no service answers")==AIOS_REFUSED && no_connection("No","not a name")==AIOS_INVALID);
    unsigned before=descriptors();
    c=usual();offer(&c);
    CHECK(aios_service_create(&p,&c,&other)==AIOS_BUSY && !other);
    char path[300];struct stat st;(void)snprintf(path,sizeof(path),"%s/test.sock",sockets);
    CHECK(stat(path,&st)==0 && S_ISSOCK(st.st_mode) && (st.st_mode&0777)==0600);

    aios_client *k=connect_to("test");aios_service_info f;
    CHECK(aios_client_describe(k,&f)==AIOS_OK && f.protocol==1 && f.message_bytes==MESSAGE && f.piece_bytes==MESSAGE && f.calls==4 && f.capabilities==0x8001);
    CHECK(!strcmp(f.name,"test") && !strcmp(f.title,"A service for tests") && !strncmp(f.software,"AIOS ",5));
    CHECK(f.state.condition==AIOS_SERVICE_READY && f.state.lanes==g.lanes && f.state.connections==1 && f.state.connection_limit==4 && !f.state.calls);
    CHECK(seen.peer.pid==getpid() && seen.peer.uid==geteuid());
    aios_client_event e;
    CHECK(aios_client_next(k,0,&e)==AIOS_BUSY && aios_client_next(k,1000000,&e)==AIOS_BUSY && aios_client_next(NULL,0,&e)==AIOS_INVALID);
    static const uint32_t sizes[]={0,1,23,24,4095,4096,4097,MESSAGE-1,MESSAGE};
    for(int i=0;i<9;i++){echo(k,sizes[i],MESSAGE);CHECK(1);}
    uint64_t id,all=0;unsigned char big[1]={0};
    CHECK(aios_client_call(k,ECHO,big,MESSAGE+1,0,&id)==AIOS_INVALID && !id && aios_client_call(k,ECHO,NULL,1,0,&id)==AIOS_INVALID);
    ends(k,call(k,FAIL,NULL,0),AIOS_CALL_FAILED,-42);
    /* What belongs to the connection is found from call to call. */
    for(uint64_t n=1;n<=3;n++){id=call(k,COUNT,NULL,0);e=next(k);CHECK(e.type==AIOS_CLIENT_PIECE && e.kind==7 && e.bytes==8 && !memcmp(e.data,&n,8));ends(k,id,AIOS_CALL_DONE,0);}
    /* By the path, in smaller pieces. */
    aios_client *small;
    CHECK(aios_client_connect(&(aios_client_config){.service=path,.piece_bytes=100},&small,NULL,0)==AIOS_OK);
    CHECK(aios_client_describe(small,&f)==AIOS_OK && f.piece_bytes==100 && f.state.connections==2);
    echo(small,1050,100);
    CHECK(aios_client_close(small)==AIOS_OK && aios_client_close(NULL)==AIOS_INVALID);

    /* The first call waits, those after it overtake it; no more than agreed. */
    uint64_t parked=call(k,PARK,NULL,0);
    AWAIT(atomic_load(&seen.parked)==1);
    echo(k,10,MESSAGE);echo(k,20,MESSAGE);
    for(int i=0;i<3;i++)(void)call(k,HOLD,NULL,0);
    CHECK(aios_client_call(k,ECHO,NULL,0,LIMIT,&id)==AIOS_BUSY && !id);
    CHECK(aios_client_ask(k)==AIOS_OK && aios_client_ask(k)==AIOS_BUSY);
    e=next(k);CHECK(e.type==AIOS_CLIENT_STATE && ((const aios_service_state*)e.data)->calls==4);
    atomic_store(&seen.open,1);
    for(int i=0;i<3;i++){e=next(k);CHECK(e.type==AIOS_CLIENT_END && e.outcome==AIOS_CALL_DONE && e.id!=parked);}
    CHECK(aios_service_resume(service,seen.last)==AIOS_OK);ends(k,parked,AIOS_CALL_DONE,0);
    AWAIT(atomic_load(&seen.ended[0])==19);
    CHECK(aios_service_resume(service,seen.last)==AIOS_STALE);
    atomic_store(&seen.open,0);

    /* Cancelled while it runs, while it is parked, after its end, never begun. */
    id=call(k,HOLD,NULL,0);AWAIT(atomic_load(&seen.holding)==4);
    CHECK(aios_client_cancel(k,id)==AIOS_OK);ends(k,id,AIOS_CALL_CANCELLED,-5);
    id=call(k,PARK,NULL,0);AWAIT(atomic_load(&seen.parked)==2);
    CHECK(aios_client_cancel(k,id)==AIOS_OK);ends(k,id,AIOS_CALL_CANCELLED,0);
    CHECK(aios_client_cancel(k,id)==AIOS_STALE && aios_client_cancel(k,id+1)==AIOS_FOREIGN && aios_client_cancel(k,0)==AIOS_FOREIGN);
    all=0;ends(k,call(k,STREAM,&all,8),AIOS_CALL_DONE,0);
    CHECK(aios_client_close(k)==AIOS_OK);
    AWAIT(stats().closed==2);
    aios_service_stats s=stats();
    CHECK(s.connections==2 && s.closed==2 && !s.refused && !s.violations && s.calls==23 && s.done==20 && s.failed==1 && s.cancelled==2 && !s.expired);
    CHECK(atomic_load(&seen.freed)==1);
    withdraw(0);
    CHECK(stat(path,&st)!=0 && descriptors()==before);
}
/* What a connection costs is bounded however slowly it reads, and nobody else waits. */
static void slow(void) {
    aios_service_config c=usual();offer(&c);
    aios_client *k=connect_to("test"),*other=connect_to("test");
    const uint64_t all=6000000;
    uint64_t id=call(k,STREAM,&all,8);
    AWAIT(stats().held_back>=1);
    CHECK(aios_client_ask(other)==AIOS_OK && next(other).type==AIOS_CLIENT_STATE);
    for(int i=0;i<50;i++)echo(other,(uint32_t)i*100,MESSAGE);
    aios_service_stats s=stats();
    CHECK(s.bytes_out<2000000);                       /* the socket's own buffer and ours */
    uint64_t got=0;
    for(;;) {
        aios_client_event e=next(k);
        if(e.type==AIOS_CLIENT_END){CHECK(e.id==id && e.outcome==AIOS_CALL_DONE);break;}
        for(size_t i=0;i<e.bytes;i++)MUST(((const unsigned char*)e.data)[i]==byte_at(got+i));
        got+=e.bytes;
    }
    CHECK(got==all);
    /* Gone in the middle of an answer. */
    s=stats();(void)call(k,STREAM,&all,8);
    AWAIT(stats().held_back>s.held_back);
    CHECK(aios_client_close(k)==AIOS_OK);
    AWAIT(atomic_load(&seen.disconnected)==1);
    CHECK(atomic_load(&seen.ended[AIOS_CALL_CANCELLED])==1 && atomic_load(&seen.freed)==2);
    echo(other,5,MESSAGE);
    CHECK(aios_client_close(other)==AIOS_OK);
    withdraw(0);
}
static void limits(void) {
    aios_service_config c=usual();c.call_ns=UINT64_C(30000000);c.connections=2;offer(&c);
    aios_client *a=connect_to("test"),*b=connect_to("test");
    CHECK(no_connection("test","taken")==AIOS_BUSY);
    /* Too long, running or parked. */
    ends(a,call(a,HOLD,NULL,0),AIOS_CALL_EXPIRED,-5);
    ends(a,call(a,PARK,NULL,0),AIOS_CALL_EXPIRED,0);
    CHECK(stats().expired==2);
    CHECK(aios_client_close(b)==AIOS_OK);AWAIT(stats().closed==1);
    atomic_store(&seen.turn_away,1);
    CHECK(no_connection("test","does not want")==AIOS_FOREIGN);
    atomic_store(&seen.turn_away,0);
    AWAIT(stats().refused==2);
    /* Gone with calls running, parked and ended; each is accounted for. */
    b=connect_to("test");
    withdraw(1);
    aios_client_event e;
    CHECK(aios_client_next(b,LIMIT,&e)==AIOS_REFUSED);
    c=usual();c.connections=2;offer(&c);
    CHECK(aios_client_close(b)==AIOS_OK && aios_client_close(a)==AIOS_OK);
    a=connect_to("test");
    (void)call(a,HOLD,NULL,0);(void)call(a,PARK,NULL,0);(void)call(a,HOLD,NULL,0);
    AWAIT(atomic_load(&seen.holding)==2 && atomic_load(&seen.parked)==1);
    CHECK(aios_client_close(a)==AIOS_OK);
    AWAIT(stats().closed==1);
    aios_service_stats s=stats();
    CHECK(s.calls==3 && s.cancelled==3 && s.closed==1 && atomic_load(&seen.ended[AIOS_CALL_CANCELLED])==3);
    /* Closing lets what was accepted finish, and says no to the rest. */
    a=connect_to("test");
    uint64_t first=call(a,HOLD,NULL,0);
    AWAIT(atomic_load(&seen.holding)==3);
    CHECK(aios_service_close(service,0,1000000)==AIOS_BUSY && no_connection("test","no service answers")==AIOS_REFUSED);
    uint64_t second=call(a,ECHO,"abc",3);
    ends(a,second,AIOS_CALL_REFUSED,AIOS_REFUSED);
    CHECK(aios_client_ask(a)==AIOS_OK);
    e=next(a);CHECK(e.type==AIOS_CLIENT_STATE && ((const aios_service_state*)e.data)->condition==AIOS_SERVICE_CLOSING);
    atomic_store(&seen.open,1);
    ends(a,first,AIOS_CALL_DONE,0);
    withdraw(0);
    CHECK(aios_client_next(a,LIMIT,&e)==AIOS_REFUSED && aios_client_call(a,ECHO,NULL,0,0,&first)==AIOS_REFUSED && aios_client_ask(a)==AIOS_REFUSED);
    CHECK(aios_client_close(a)==AIOS_OK);
    /* Ordered within a connection, whatever the lanes would allow. */
    c=usual();c.flags=AIOS_SERVICE_ORDERED;offer(&c);
    a=connect_to("test");
    first=call(a,PARK,NULL,0);
    for(uint32_t i=0;i<3;i++)(void)call(a,COUNT,NULL,0);
    AWAIT(atomic_load(&seen.parked)==1);
    CHECK(aios_client_next(a,20000000,&e)==AIOS_BUSY);
    CHECK(aios_service_resume(service,seen.last)==AIOS_OK);
    ends(a,first,AIOS_CALL_DONE,0);
    for(uint64_t n=1;n<4;n++){e=next(a);CHECK(e.id==first+n && !memcmp(e.data,&n,8));ends(a,first+n,AIOS_CALL_DONE,0);}
    CHECK(aios_client_close(a)==AIOS_OK);
    withdraw(0);
}
/* Zero entitlement: nobody new, everything else stays and goes on afterwards. */
static void governed(void) {
    aios_service_config c=usual();offer(&c);
    aios_client *k=connect_to("test");
    echo(k,100,MESSAGE);
    rig_capacity(&g,0);
    CHECK(no_connection("test","no capacity")==AIOS_REFUSED);
    uint64_t a=call(k,ECHO,"one",3),b=call(k,ECHO,"two",3);
    CHECK(aios_client_ask(k)==AIOS_OK);
    aios_client_event e=next(k);
    CHECK(e.type==AIOS_CLIENT_STATE && ((const aios_service_state*)e.data)->condition==AIOS_SERVICE_WAITING && !((const aios_service_state*)e.data)->lanes);
    CHECK(aios_client_next(k,20000000,&e)==AIOS_BUSY && stats().calls==3 && stats().done==1);
    /* One of them is given up meanwhile. */
    CHECK(aios_client_cancel(k,b)==AIOS_OK);ends(k,b,AIOS_CALL_CANCELLED,0);
    rig_capacity(&g,2);
    e=next(k);CHECK(e.type==AIOS_CLIENT_PIECE && e.id==a && e.bytes==3 && !memcmp(e.data,"one",3));ends(k,a,AIOS_CALL_DONE,0);
    /* And a connection can end without any entitlement. */
    rig_capacity(&g,0);
    CHECK(aios_client_close(k)==AIOS_OK);AWAIT(atomic_load(&seen.disconnected)==1);
    rig_capacity(&g,g.lanes);
    withdraw(0);
}

/* A measurement that is out of date, as after everything stood still, says nothing about
   capacity: whoever comes then has a place with the next one, or a refusal in the end. */
static void out_of_date(void){g.validity=1;rig_capacity(&g,2);}
/* What the control service publishes once it has looked, and found nothing it can use. */
static void nothing_to_go_by(void) {
    uint64_t t;aios_entitlement e;
    MUST(g.platform.monotonic_ns(g.platform.context,&t)==0 && aios_fms_tick(g.fms,NULL,NULL,t,&e)==AIOS_OK);
    CHECK(e.drain && !e.permitted);
}
static void *measured_again(void *validity) {
    (void)poll(NULL,0,60);
    g.validity=*(const uint64_t*)validity;rig_capacity(&g,2);
    return NULL;
}
static void outdated(void) {
    uint64_t validity=g.validity;pthread_t other;char why[200];aios_client *k;
    aios_service_config c=usual();offer(&c);
    for(uint32_t looked=0;looked<2;looked++) {
        out_of_date();
        if(looked)nothing_to_go_by();
        MUST(pthread_create(&other,NULL,measured_again,&validity)==0);
        k=connect_to("test");
        MUST(pthread_join(other,NULL)==0);
        echo(k,100,MESSAGE);
        CHECK(aios_client_close(k)==AIOS_OK);AWAIT(stats().closed==looked+1);
    }
    /* More of them than there are places give up meanwhile, and take none. */
    out_of_date();
    for(uint32_t i=0;i<2*c.connections;i++) {
        CHECK(aios_client_connect(&(aios_client_config){.service="test",.directory=sockets,.timeout_ns=10000000},&k,why,sizeof(why))==AIOS_BUSY && strstr(why,"in time"));
        AWAIT(stats().refused==i+1);
    }
    struct timespec from,to;MUST(clock_gettime(CLOCK_MONOTONIC,&from)==0);
    CHECK(no_connection("test","no capacity")==AIOS_REFUSED);
    MUST(clock_gettime(CLOCK_MONOTONIC,&to)==0);
    const double took=(double)(to.tv_sec-from.tv_sec)+(double)(to.tv_nsec-from.tv_nsec)/1e9;
    CHECK(took>1.5);
    /* None at all is an answer at once. */
    g.validity=validity;rig_capacity(&g,0);
    CHECK(no_connection("test","no capacity")==AIOS_REFUSED);
    MUST(clock_gettime(CLOCK_MONOTONIC,&from)==0);
    CHECK((double)(from.tv_sec-to.tv_sec)+(double)(from.tv_nsec-to.tv_nsec)/1e9<1.0);
    AWAIT(stats().refused==2*c.connections+2);          /* counted after the answer has been sent */
    CHECK(atomic_load(&seen.connected)==2);
    rig_capacity(&g,g.lanes);
    withdraw(0);
}

/* --- peers that speak it by hand --------------------------------------------------- */
static int dial(void) {
    struct sockaddr_un a;memset(&a,0,sizeof(a));a.sun_family=AF_UNIX;
    (void)snprintf(a.sun_path,sizeof(a.sun_path),"%s/test.sock",sockets);
    int fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
    MUST(fd>=0 && connect(fd,(struct sockaddr*)&a,sizeof(a))==0);
    return fd;
}
static void put(int fd,const void *data,size_t n){(void)!send(fd,data,n,MSG_NOSIGNAL);}
static void frame(int fd,uint32_t type,uint64_t id,uint32_t value,const void *data,uint32_t n) {
    unsigned char m[WIRE_HEAD+256];MUST(n<=256);
    wire_put_head(m,&(wire_head){n,type,id,value,0});if(n)memcpy(m+WIRE_HEAD,data,n);
    put(fd,m,WIRE_HEAD+n);
}
static void hello(int fd,uint32_t magic,uint32_t lowest,uint32_t highest) {
    unsigned char b[16];wire_put32(b,magic);wire_put32(b+4,lowest);wire_put32(b+8,highest);wire_put32(b+12,0);
    frame(fd,WIRE_HELLO,0,0,b,16);
}
/* Reads one frame. 0: the connection has ended. */
static uint32_t get(int fd,wire_head *h,unsigned char *data) {
    unsigned char m[WIRE_HEAD];
    if(recv(fd,m,WIRE_HEAD,MSG_WAITALL)!=WIRE_HEAD)return 0;
    *h=wire_get_head(m);MUST(h->bytes<=512);
    if(h->bytes)MUST(recv(fd,data,h->bytes,MSG_WAITALL)==(ssize_t)h->bytes);
    return h->type;
}
static int greeted(void) {
    int fd=dial();wire_head h;unsigned char d[512];
    hello(fd,WIRE_MAGIC,1,1);MUST(get(fd,&h,d)==WIRE_WELCOME && h.value==1 && h.bytes==WIRE_WELCOME_BYTES);
    return fd;
}
static void refused(int fd,int status) {
    wire_head h;unsigned char d[512];
    CHECK(get(fd,&h,d)==WIRE_REFUSE && (int)h.value==status && h.bytes>12 && wire_get32(d)==WIRE_MAGIC && wire_get32(d+4)==1 && wire_get32(d+8)==1);
    CHECK(!get(fd,&h,d));
    (void)close(fd);
}
static void by_hand(void) {
    aios_service_config c=usual();offer(&c);
    wire_head h;unsigned char d[512];
    int fd=dial();hello(fd,0x20544547,1,1);refused(fd,AIOS_FOREIGN);          /* "GET " */
    fd=dial();hello(fd,WIRE_MAGIC,2,9);refused(fd,AIOS_FOREIGN);
    fd=dial();frame(fd,WIRE_CALL,1,ECHO,"0123456789abcdef",16);refused(fd,AIOS_FOREIGN);
    fd=dial();hello(fd,WIRE_MAGIC,0,7);CHECK(get(fd,&h,d)==WIRE_WELCOME && h.value==1);     /* the common one */
    /* A newer peer may ask for less than it could do; numbers may leave gaps. */
    frame(fd,WIRE_CALL,5,ECHO,"xy",2);
    CHECK(get(fd,&h,d)==WIRE_PIECE && h.id==5 && h.bytes==2 && !memcmp(d,"xy",2) && get(fd,&h,d)==WIRE_END && h.value==AIOS_CALL_DONE);
    frame(fd,WIRE_CANCEL,5,0,NULL,0);frame(fd,WIRE_CANCEL,99,0,NULL,0);               /* too late, never there */
    frame(fd,WIRE_ASK,17,0,NULL,0);CHECK(get(fd,&h,d)==WIRE_STATE && h.id==17 && h.bytes==WIRE_STATE_BYTES);
    frame(fd,WIRE_CALL,5,ECHO,"xy",2);refused(fd,AIOS_INVALID);
    fd=greeted();frame(fd,77,1,0,NULL,0);refused(fd,AIOS_INVALID);
    fd=greeted();frame(fd,WIRE_WELCOME,1,0,"abc",3);refused(fd,AIOS_INVALID);
    unsigned char m[WIRE_HEAD];
    fd=greeted();wire_put_head(m,&(wire_head){MESSAGE+1,WIRE_CALL,1,ECHO,0});put(fd,m,sizeof(m));refused(fd,AIOS_INVALID);
    fd=greeted();wire_put_head(m,&(wire_head){UINT32_MAX,WIRE_CALL,1,ECHO,0});put(fd,m,sizeof(m));refused(fd,AIOS_INVALID);
    fd=greeted();for(uint64_t i=1;i<=5;i++)frame(fd,WIRE_CALL,i,PARK,NULL,0);refused(fd,AIOS_INVALID);
    /* Byte by byte. */
    fd=greeted();wire_put_head(m,&(wire_head){4,WIRE_CALL,1,ECHO,0});
    for(int i=0;i<WIRE_HEAD;i++){put(fd,m+i,1);if(i%5==0)rig_nap();}
    for(int i=0;i<4;i++){put(fd,&"wxyz"[i],1);rig_nap();}
    CHECK(get(fd,&h,d)==WIRE_PIECE && h.bytes==4 && !memcmp(d,"wxyz",4) && get(fd,&h,d)==WIRE_END);
    /* Gone within a message. */
    wire_put_head(m,&(wire_head){100,WIRE_CALL,2,ECHO,0});put(fd,m,sizeof(m));put(fd,"half",4);(void)close(fd);
    /* Never says anything: let go after a while, and no place is lost to it. */
    AWAIT(stats().connections==stats().refused+stats().closed);
    int silent[4];for(int i=0;i<4;i++)silent[i]=dial();
    AWAIT(no_connection("test","taken")==AIOS_BUSY);
    CHECK(!get(silent[0],&h,d) && !get(silent[3],&h,d));
    for(int i=0;i<4;i++)(void)close(silent[i]);
    AWAIT(stats().connections==stats().refused+stats().closed);
    /* Anything at all, after a proper greeting and without one. */
    uint64_t x=88172645463325252u;
    for(int round=0;round<300;round++) {
        fd=round%3?greeted():dial();
        unsigned char junk[300];
        for(size_t i=0;i<sizeof(junk);i++){x^=x<<13;x^=x>>7;x^=x<<17;junk[i]=(unsigned char)x;}
        if(round%3==2){wire_put_head(junk,&(wire_head){(uint32_t)(x%200),(uint32_t)(x>>8)%12,(x>>16)%9,(uint32_t)(x>>32)%9,0});}
        put(fd,junk,(size_t)(x%sizeof(junk)));
        if(round%2){(void)shutdown(fd,SHUT_WR);while(recv(fd,junk,sizeof(junk),0)>0){}}
        (void)close(fd);
    }
    aios_client *k=connect_to("test");echo(k,1000,MESSAGE);CHECK(aios_client_close(k)==AIOS_OK);
    AWAIT(stats().connections==stats().refused+stats().closed);
    aios_service_stats s=stats();
    CHECK(s.violations>=11 && s.calls==s.done+s.failed+s.cancelled+s.expired);
    withdraw(0);
}
/* A service that is no better. Whatever it says, the client ends every call once. */
static void *bad_service(void *argument) {
    int listener=*(int*)argument;
    for(int round=0;round<8;round++) {
        int fd=accept(listener,NULL,NULL);unsigned char d[600];wire_head h;
        MUST(fd>=0 && get(fd,&h,d)==WIRE_HELLO);
        if(round==0){put(fd,"HTTP/1.1 400 Bad Request\r\n\r\n",28);(void)close(fd);continue;}
        if(round==1){(void)close(fd);continue;}
        unsigned char w[WIRE_WELCOME_BYTES];memset(w,'A',sizeof(w));                /* names without end */
        wire_put32(w,WIRE_MAGIC);wire_put32(w+4,round==2?2:1);wire_put32(w+8,1000);wire_put32(w+12,1000);wire_put32(w+16,2);
        frame(fd,WIRE_WELCOME,0,1,w,WIRE_WELCOME_BYTES);
        if(round==2){(void)close(fd);continue;}
        MUST(get(fd,&h,d)==WIRE_CALL && h.id==1 && get(fd,&h,d)==WIRE_CALL && h.id==2);
        if(round==3)frame(fd,WIRE_PIECE,9,0,"x",1);                                 /* nobody asked */
        if(round==4){unsigned char m[WIRE_HEAD];wire_put_head(m,&(wire_head){1001,WIRE_PIECE,1,0,0});put(fd,m,WIRE_HEAD);}
        if(round==5){frame(fd,WIRE_END,1,0,NULL,0);frame(fd,WIRE_END,1,0,NULL,0);}  /* twice */
        if(round==6)frame(fd,WIRE_END,1,9,NULL,0);
        if(round==7)frame(fd,WIRE_CANCEL,1,0,NULL,0);                               /* not its to say */
        (void)get(fd,&h,d);(void)close(fd);
    }
    return NULL;
}
static void bad_services(void) {
    struct sockaddr_un a;memset(&a,0,sizeof(a));a.sun_family=AF_UNIX;
    (void)snprintf(a.sun_path,sizeof(a.sun_path),"%s/bad.sock",sockets);
    int listener=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);pthread_t t;
    CHECK(bind(listener,(struct sockaddr*)&a,sizeof(a))==0 && listen(listener,4)==0 && pthread_create(&t,NULL,bad_service,&listener)==0);
    CHECK(no_connection("bad","not an AIOS service")==AIOS_FOREIGN && no_connection("bad","closed")==AIOS_REFUSED);
    CHECK(no_connection("bad","makes no sense")==AIOS_FOREIGN);
    for(int round=3;round<8;round++) {
        aios_client *k=connect_to("bad");aios_service_info f;aios_client_event e;
        CHECK(aios_client_describe(k,&f)==AIOS_OK && strlen(f.name)==AIOS_SERVICE_NAME_MAX && strlen(f.title)==AIOS_SERVICE_TITLE_MAX);
        MUST(call(k,1,"a",1)==1 && call(k,1,"b",1)==2);
        unsigned ended_[3]={0};int rc;
        while((rc=aios_client_next(k,LIMIT,&e))==AIOS_OK){MUST(e.type==AIOS_CLIENT_END && e.id<3);ended_[e.id]++;MUST(e.outcome==(round==5 && e.id==1?AIOS_CALL_DONE:AIOS_CALL_LOST));}
        CHECK(rc==AIOS_REFUSED && ended_[1]==1 && ended_[2]==1);
        CHECK(aios_client_close(k)==AIOS_OK);
    }
    CHECK(pthread_join(t,NULL)==0);(void)close(listener);(void)unlink(a.sun_path);
}

/* --- many, and other processes ------------------------------------------------------- */
static void *many_calls(void *argument) {
    uint32_t seed=*(uint32_t*)argument;
    for(int round=0;round<3;round++) {
        aios_client *k=connect_to("test");
        uint64_t waiting[4]={0};uint32_t size[4]={0},open=0;unsigned char m[MESSAGE];
        for(int sent=0,over=0;over<400;) {
            while(sent<400 && open<4) {
                int at=0;while(waiting[at])at++;
                seed=seed*1664525u+1013904223u;size[at]=(seed>>8)%(seed&64?MESSAGE:200);
                memset(m,(int)(size[at]&255),size[at]);
                waiting[at]=call(k,ECHO,m,size[at]);open++;sent++;
            }
            aios_client_event e=next(k);
            int at=0;while(at<4 && waiting[at]!=e.id)at++;
            MUST(at<4);
            if(e.type==AIOS_CLIENT_PIECE){MUST(e.bytes==size[at]);for(size_t i=0;i<e.bytes;i++)MUST(((const unsigned char*)e.data)[i]==(size[at]&255));}
            else {MUST(e.type==AIOS_CLIENT_END && e.outcome==AIOS_CALL_DONE);waiting[at]=0;open--;over++;}
        }
        MUST(aios_client_close(k)==AIOS_OK);
    }
    return NULL;
}
static void many(void) {
    aios_service_config c=usual();c.connections=16;offer(&c);
    pthread_t t[8];uint32_t seed[8];
    for(uint32_t i=0;i<8;i++){seed[i]=i+1;CHECK(pthread_create(&t[i],NULL,many_calls,&seed[i])==0);}
    for(int i=0;i<8;i++)CHECK(pthread_join(t[i],NULL)==0);
    AWAIT(stats().closed==24);
    aios_service_stats s=stats();
    CHECK(s.calls==9600 && s.done==9600 && s.bytes_in==s.bytes_out && !s.violations && !s.refused);
    CHECK(atomic_load(&seen.ended[0])==9600);
    withdraw(0);
}
static pid_t other_process(void) {
    int ready[2];char one;
    MUST(pipe(ready)==0);
    pid_t child=fork();MUST(child>=0);
    if(!child) {
        open_runtime(2);
        aios_service_config c=usual();offer(&c);
        MUST(write(ready[1],"x",1)==1);
        for(;;)(void)pause();
    }
    (void)close(ready[1]);MUST(read(ready[0],&one,1)==1);(void)close(ready[0]);
    return child;
}
/* Longer without a peer than one has for its greeting. */
static void idle(void) {
    aios_service_config c=usual();offer(&c);
    MUST(poll(NULL,0,2200)==0);
    aios_client *k=connect_to("test");echo(k,9,MESSAGE);
    CHECK(aios_client_close(k)==AIOS_OK);
    withdraw(0);
}
static void processes(void) {
    pid_t child=other_process();
    aios_client *k=connect_to("test");
    for(uint32_t i=0;i<100;i++)echo(k,i,MESSAGE);
    uint64_t a=call(k,HOLD,NULL,0),b=call(k,PARK,NULL,0);
    /* Killed. Both calls have an end, the name is free again, and the remnant of the
       socket is in nobody's way. */
    MUST(kill(child,SIGKILL)==0 && waitpid(child,NULL,0)==child);
    aios_client_event e=next(k);CHECK(e.type==AIOS_CLIENT_END && e.outcome==AIOS_CALL_LOST && (e.id==a || e.id==b));
    e=next(k);CHECK(e.type==AIOS_CLIENT_END && e.outcome==AIOS_CALL_LOST);
    CHECK(aios_client_next(k,LIMIT,&e)==AIOS_REFUSED && no_connection("test","no service answers")==AIOS_REFUSED);
    CHECK(aios_client_close(k)==AIOS_OK);
    child=other_process();
    k=connect_to("test");echo(k,77,MESSAGE);
    /* Stopped, it accepts nobody; that is noticed in time. */
    int how;MUST(kill(child,SIGSTOP)==0 && waitpid(child,&how,WUNTRACED)==child && WIFSTOPPED(how));
    aios_client *late;char why[100];
    CHECK(aios_client_connect(&(aios_client_config){.service="test",.directory=sockets,.timeout_ns=30000000},&late,why,sizeof(why))==AIOS_BUSY && strstr(why,"in time"));
    CHECK(aios_client_ask(k)==AIOS_OK && aios_client_next(k,30000000,&e)==AIOS_BUSY);
    MUST(kill(child,SIGCONT)==0);
    CHECK(next(k).type==AIOS_CLIENT_STATE);
    CHECK(aios_client_close(k)==AIOS_OK);
    MUST(kill(child,SIGKILL)==0 && waitpid(child,NULL,0)==child);
    /* Another user, if this test may become one: neither side talks to the other. */
    if(geteuid()==0) {
        child=other_process();
        char path[300];(void)snprintf(path,sizeof(path),"%s/test.sock",sockets);
        MUST(chmod(home,0711)==0 && chmod(sockets,0711)==0 && chmod(path,0666)==0);
        pid_t stranger=fork();MUST(stranger>=0);
        if(!stranger) {
            aios_client *x;char w[200];
            if(setgid(65534)!=0 || setuid(65534)!=0)_exit(3);
            int rc=aios_client_connect(&(aios_client_config){.service="test",.directory=sockets,.timeout_ns=LIMIT},&x,w,sizeof(w));
            if(rc!=AIOS_REFUSED || !strstr(w,"closed"))_exit(1);       /* root may be talked to, but does not answer */
            _exit(0);
        }
        int status;MUST(waitpid(stranger,&status,0)==stranger && WIFEXITED(status));
        if(WEXITSTATUS(status)!=3)MUST(WEXITSTATUS(status)==0);
        MUST(kill(child,SIGKILL)==0 && waitpid(child,NULL,0)==child);
        MUST(chmod(home,0700)==0 && chmod(sockets,0700)==0);
    }
}
int main(void) {
    if(!mkdtemp(home))return 1;
    (void)snprintf(sockets,sizeof(sockets),"%s/services",home);
    processes();                           /* first: it forks */
    open_runtime(4);
    ordinary();slow();limits();governed();outdated();by_hand();bad_services();many();idle();
    rig_finish(&g);rig_shut(&g);
    char path[300];(void)snprintf(path,sizeof(path),"%s/test.lock",sockets);
    CHECK(unlink(path)==0 && rmdir(sockets)==0 && rmdir(home)==0);
    SUITE_END("local_service");
    return 0;
}
