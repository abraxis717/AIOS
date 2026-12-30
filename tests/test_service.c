/* JSON reader, profiles, whole instances and the diagnostics socket. */
#define _GNU_SOURCE
#include "support/aios_test.h"
#include "aios/instance.h"
#include "aios/simulated.h"
#include "aios/version.h"
#include "aios/workload.h"
#include "json.h"
#include <dirent.h>
#include <pthread.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static void reader(void) {
    static const char *const good[]={"{}","[]","null"," true ","-0.5e+3","[1,2,[3]]","{\"a\":{\"b\":\"\\u00e4\\ud83d\\ude00\\n\"}}","\"\""};
    static const char *const bad[]={"","{","[1,]","{\"a\"}","{\"a\":1,}","{\"a\":1,\"a\":2}","01","1.","+1","nul","\"\\x\"","\"\\ud800\"",
        "\"\\u0000\"","[1] 2","\"a","{'a':1}","// c\n1","1e999","\"\t\"","{a:1}"};
    char error[120];
    for(size_t i=0;i<sizeof(good)/sizeof(*good);i++){json *j=aios_json_parse(good[i],strlen(good[i]),error,sizeof(error));CHECK(j && !*error);aios_json_free(j);}
    for(size_t i=0;i<sizeof(bad)/sizeof(*bad);i++)CHECK(!aios_json_parse(bad[i],strlen(bad[i]),error,sizeof(error)) && !strncmp(error,"line ",5));
    json *j=aios_json_parse(good[6],strlen(good[6]),NULL,0);
    CHECK(!strcmp(aios_json_path(j,"a.b")->text,"\xc3\xa4\xf0\x9f\x98\x80\n") && !aios_json_path(j,"a.c") && !aios_json_path(j,"a.b.c"));
    aios_json_free(j);
    char deep[200];memset(deep,'[',100);memset(deep+100,']',100);
    CHECK(!aios_json_parse(deep,200,error,sizeof(error)) && strstr(error,"deep"));
    CHECK(!aios_json_parse("[\n\n x]",7,error,sizeof(error)) && !strncmp(error,"line 3:",7));
    /* Every prefix of a valid text is refused without harm. */
    const char *t="{\"a\":[1.5,\"x\\u0041\",{\"b\":null}],\"c\":false}";
    for(size_t n=0;n<strlen(t);n++)CHECK(!aios_json_parse(t,n,error,sizeof(error)));
}
static int parse(const char *t,aios_profile *p,char *e){return aios_profile_parse(t,strlen(t),p,e,200);}
static void profiles(void) {
    aios_profile p,before;char e[200];
    aios_profile_defaults(&p);before=p;
    CHECK(parse("{\"lanes\":3,\"memory\":{\"arena_mib\":8},\"cpu\":{\"cores_per_lane\":0.5},\"diagnostics\":false,\"name\":\"a-1\"}",&p,e)==AIOS_OK);
    CHECK(p.lanes==3 && p.arena_bytes==8u<<20 && p.cores_per_lane>0.49 && !p.diagnostics && !strcmp(p.name,"a-1") && p.contexts==before.contexts);
    static const struct {const char *text,*says;} bad[]={
        {"{\"lanes\":0}","lanes"},{"{\"lanes\":65}","64"},{"{\"lanes\":1.5}","whole"},{"{\"lanes\":\"2\"}","lanes"},{"{\"lane\":2}","unknown"},
        {"{\"memory\":{\"arena\":2}}","unknown"},{"{\"memroy\":{}}","unknown section"},{"{\"memory\":3}","unknown"},{"{\"format\":2}","format"},
        {"{\"name\":\"A b\"}","name"},{"{\"name\":\"../x\"}","name"},{"[]","object"},{"{\"diagnostics\":1}","true or false"},
        {"{\n\"lanes\":2,\n\"contexts\":-1}","line 3"},{"{\"sampling\":{\"interval_ms\":1000,\"validity_ms\":1500}}","twice"},
        {"{\"memory\":{\"arena_mib\":64,\"cap_mib\":64}}","smaller"},{"{\"memory\":{\"warning_available_mib\":1,\"critical_available_mib\":2}}","above"}};
    for(size_t i=0;i<sizeof(bad)/sizeof(*bad);i++) {
        before=p;
        CHECK(parse(bad[i].text,&p,e)==AIOS_INVALID && strstr(e,bad[i].says) && !memcmp(&p,&before,sizeof(p)));
    }
    CHECK(aios_profile_load("/nonexistent/x.json",&p,e,sizeof(e))==AIOS_REFUSED && strstr(e,"/nonexistent"));
    /* The second part of a profile. Whoever does not take it still hears of mistakes in it. */
    aios_tuning n,usual;aios_tuning_defaults(&usual);n=usual;
    CHECK(usual.size==sizeof(usual) && usual.spin_ns<=AIOS_POOL_SPIN_MAX && usual.pressure_events==1);
    const char *all="{\"execution\":{\"spin_us\":50},\"memory\":{\"trim_after_ms\":0},"
        "\"sampling\":{\"idle_interval_ms\":900,\"watch_ms\":10,\"pressure_events\":false}}";
    CHECK(aios_profile_parse_tuned(all,strlen(all),&p,&n,e,sizeof(e))==AIOS_OK);
    CHECK(n.spin_ns==50000 && !n.trim_after_ns && n.idle_interval_ns==900000000 && n.watch_ns==10000000 && !n.pressure_events);
    CHECK(parse(all,&p,e)==AIOS_OK);
    CHECK(parse("{\"execution\":{\"spin_us\":1001}}",&p,e)==AIOS_INVALID && strstr(e,"spin_us"));
    static const char *const odd[]={"{\"sampling\":{\"idle_interval_ms\":100}}","{\"sampling\":{\"idle_interval_ms\":1500}}"};
    for(int i=0;i<2;i++) {
        aios_tuning kept=n;
        CHECK(aios_profile_parse_tuned(odd[i],strlen(odd[i]),&p,&n,e,sizeof(e))==AIOS_INVALID && strstr(e,"idle_interval_ms"));
        CHECK(!memcmp(&n,&kept,sizeof(n)));
    }
    n.size=8;CHECK(aios_profile_parse_tuned(all,strlen(all),&p,&n,e,sizeof(e))==AIOS_INVALID);
    aios_instance *none=(aios_instance*)1;
    CHECK(aios_instance_open_tuned(&p,&n,&none)==AIOS_INVALID && !none);
    /* All of it in one structure, which is the one that grows. */
    aios_setup u;
    CHECK(aios_setup_defaults(&u,sizeof(u)-8)==AIOS_INVALID && aios_setup_defaults(&u,sizeof(u))==AIOS_OK && u.size==sizeof(u) && !u.shared);
    CHECK(u.placement.policy==AIOS_PLACE_SYSTEM && u.placement.node==AIOS_TOPOLOGY_NONE && u.profile.lanes==2 && u.tuning.size==sizeof(aios_tuning));
    const char *whole="{\"lanes\":3,\"cpu\":{\"placement\":\"cores\",\"reserved_processors\":1},\"execution\":{\"spin_us\":7}}";
    CHECK(aios_setup_parse(whole,strlen(whole),&u,e,sizeof(e))==AIOS_OK && u.profile.lanes==3 && u.tuning.spin_ns==7000);
    CHECK(u.placement.policy==AIOS_PLACE_CORES && u.placement.reserved_processors==1);
    CHECK(parse(whole,&p,e)==AIOS_OK && p.lanes==3);            /* the older calls check it and leave it */
    static const struct {const char *text,*says;} wrong[]={
        {"{\"cpu\":{\"placement\":\"pinned\"}}","\"cores\""},{"{\"cpu\":{\"placement\":1}}","cpu.placement"},
        {"{\"cpu\":{\"reserved_processors\":-1}}","reserved_processors"},{"{\"cpu\":{\"placement\":\"system\"}}","no effect"}};
    for(size_t i=0;i<sizeof(wrong)/sizeof(*wrong);i++) {
        aios_setup kept=u;
        CHECK(aios_setup_parse(wrong[i].text,strlen(wrong[i].text),&u,e,sizeof(e))==AIOS_INVALID && strstr(e,wrong[i].says));
        CHECK(!memcmp(&kept,&u,sizeof(u)));
    }
    u.size=8;CHECK(aios_setup_parse(whole,strlen(whole),&u,e,sizeof(e))==AIOS_INVALID && aios_instance_open_setup(&u,&none)==AIOS_INVALID);
    static const char *const shipped[]={"live","workstation","balanced","high-throughput","low-latency","conservative"};
    for(int i=0;i<6;i++) {
        char path[400];(void)snprintf(path,sizeof(path),"%s/config/profiles/%s.json",AIOS_SOURCE_DIR,shipped[i]);
        aios_profile_defaults(&p);CHECK(aios_profile_load(path,&p,e,sizeof(e))==AIOS_OK && !strcmp(p.name,shipped[i]));
    }
}
static int step(void *user,aios_lane_view *v){(*(int*)user)++;v->operations=1;return AIOS_TASK_DONE;}
static json *ask(const char *path) {
    struct sockaddr_un a;memset(&a,0,sizeof(a));a.sun_family=AF_UNIX;strcpy(a.sun_path,path);
    char b[AIOS_DIAGNOSTICS_MAX+1];size_t n=0;ssize_t r=0;   /* several threads ask at once */
    int fd=socket(AF_UNIX,SOCK_STREAM,0);
    if(connect(fd,(struct sockaddr*)&a,sizeof(a))!=0){close(fd);return NULL;}
    while((r=recv(fd,b+n,sizeof(b)-n,0))>0)n+=(size_t)r;
    close(fd);return aios_json_parse(b,n,NULL,0);
}
static atomic_int asked;
static void *asker(void *path) {
    for(int i=0;i<100;i++){json *j=ask(path);if(j)atomic_fetch_add(&asked,1);aios_json_free(j);}
    return NULL;
}
static int quick(void *user,aios_lane_view *v){atomic_fetch_add((atomic_uint*)user,1);v->operations=1;return AIOS_TASK_DONE;}
static void heard(void *user,const aios_entitlement *e){if(e->permitted)atomic_store((atomic_uint*)user,e->lane_ceiling);}
/* Two parts of a program that know nothing of each other but the function. */
typedef struct {aios_instance *i;aios_instance_parts p;aios_async *own;aios_drone context;} part;
static void join(part *x,const aios_profile *c) {
    CHECK(aios_instance_open_shared(c,NULL,&x->i)==AIOS_OK && aios_instance_get(x->i,&x->p)==AIOS_OK);
    MUST(aios_instance_wait(x->i,UINT64_C(60000000000))==AIOS_OK);
    CHECK(aios_async_create(x->p.threads,&(aios_async_config){.capacity=16},x->p.pool,&x->own)==AIOS_OK);
    CHECK(aios_context_admit(x->p.authority,&(aios_context_config){4096},&x->context)==AIOS_OK);
}
static void use(part *x,atomic_uint *ran) {
    aios_request r;aios_completion c;
    aios_request_spec q={.context=x->context,.run=quick,.user=ran,.width=1};
    unsigned before=atomic_load(ran);
    CHECK(aios_async_submit(x->own,&q,&r)==AIOS_OK && aios_async_wait(x->own,r,UINT64_C(60000000000),&c)==AIOS_OK);
    CHECK(c.outcome==AIOS_TASK_COMPLETED && atomic_load(ran)==before+1);
}
static int leave(part *x) {
    if(x->own)CHECK(aios_async_close(x->own,AIOS_POOL_DRAIN)==AIOS_OK && aios_async_destroy(x->own)==AIOS_OK);
    x->own=NULL;
    return aios_instance_close(x->i,0);
}
/* Placement as a profile asks for it, seen from the program and in the snapshot. */
static void placed(void) {
    aios_setup u;aios_instance *i;aios_instance_parts p;aios_placement_info w;atomic_uint ran=0;
    static const char *const policy[]={"system","processors","cores","node"};
    for(uint32_t k=0;k<4;k++) {
        CHECK(aios_setup_defaults(&u,sizeof(u))==AIOS_OK);
        strcpy(u.profile.name,"placed");u.placement.policy=k;u.profile.sample_interval_ns=100000000;u.profile.host_reserve_bytes=0;u.profile.cores_per_lane=0.05;
        u.shared=k==1;
        CHECK(aios_instance_open_setup(&u,&i)==AIOS_OK && aios_instance_get(i,&p)==AIOS_OK && aios_instance_get_placement(i,&w)==AIOS_OK);
        /* One that is not to be had here is none, and nothing else is lost by it. */
        CHECK(!k?!w.lanes && !w.policy && w.node==AIOS_TOPOLOGY_NONE:!w.lanes || w.lanes==2);
        MUST(aios_instance_wait(i,UINT64_C(60000000000))==AIOS_OK);
        part x={.i=i,.p=p};
        CHECK(aios_async_create(p.threads,&(aios_async_config){.capacity=16},p.pool,&x.own)==AIOS_OK);
        CHECK(aios_context_admit(p.authority,&(aios_context_config){4096},&x.context)==AIOS_OK);
        use(&x,&ran);
        static char b[AIOS_DIAGNOSTICS_MAX];size_t n;
        CHECK(aios_diagnostics_snapshot(p.diagnostics,b,sizeof(b),&n)==AIOS_OK);
        json *j=aios_json_parse(b,n,NULL,0);
        CHECK(j && aios_json_path(j,"placement") && aios_json_path(j,"placement")->type==(w.lanes?JSON_OBJECT:JSON_NULL));
        if(w.lanes) {
            CHECK(!strcmp(aios_json_path(j,"placement.policy")->text,policy[w.policy]));
            CHECK(aios_instance_get_placement(i,&w)==AIOS_OK && w.placed+w.refused==2);
            CHECK(aios_json_path(j,"placement.placed")->number+aios_json_path(j,"placement.not_placed")->number>=1);
        }
        aios_json_free(j);
        CHECK(aios_async_close(x.own,AIOS_POOL_DRAIN)==AIOS_OK && aios_async_destroy(x.own)==AIOS_OK);
        CHECK(aios_context_retire(p.authority,x.context)==AIOS_OK && aios_instance_close(i,0)==AIOS_OK);
    }
}
static void together(void) {
    aios_profile c;aios_profile_defaults(&c);strcpy(c.name,"shared");c.lanes=2;c.diagnostics=0;c.sample_interval_ns=UINT64_C(100000000);
    aios_profile other=c;other.lanes=7;
    aios_instance *i=(aios_instance*)1;part a,b;atomic_uint ran,lanes;
    atomic_init(&ran,0);atomic_init(&lanes,0);
    CHECK(aios_instance_open_shared(NULL,NULL,&i)==AIOS_REFUSED && !i && aios_instance_open_shared(&c,NULL,NULL)==AIOS_INVALID);
    c.lanes=0;CHECK(aios_instance_open_shared(&c,NULL,&i)==AIOS_INVALID && !i);c.lanes=2;
    join(&a,&c);join(&b,&other);
    CHECK(a.i==b.i && a.p.authority==b.p.authority && a.p.pool==b.p.pool && a.own!=b.own);
    aios_lane_status l;CHECK(aios_authority_lanes(b.p.authority,&l)==AIOS_OK && l.capacity==2);
    /* An instance opened the other way is not it. */
    CHECK(aios_instance_open(&c,&i)==AIOS_OK && i!=a.i && aios_instance_close(i,0)==AIOS_OK);
    aios_control_listener *ear;
    CHECK(aios_control_listen(b.p.control,&(aios_control_listener_config){.changed=heard,.user=&lanes},&ear)==AIOS_OK);
    use(&a,&ran);use(&b,&ran);
    while(!atomic_load(&lanes))usleep(1000);
    CHECK(atomic_load(&lanes)<=2);
    /* The first leaves; for the second nothing changes. */
    CHECK(aios_context_retire(a.p.authority,a.context)==AIOS_OK && leave(&a)==AIOS_OK);
    use(&b,&ran);
    CHECK(aios_instance_open_shared(NULL,NULL,&i)==AIOS_OK && i==b.i && aios_instance_close(i,0)==AIOS_OK);
    /* The last finds a listener and a context left over, and nobody can join any more. */
    CHECK(leave(&b)==AIOS_BUSY && aios_instance_open_shared(&c,NULL,&i)==AIOS_BUSY && !i);
    while(aios_control_unlisten(ear)==AIOS_BUSY)usleep(1000);
    CHECK(leave(&b)==AIOS_BUSY && aios_context_retire(b.p.authority,b.context)==AIOS_OK && leave(&b)==AIOS_OK);
    CHECK(aios_instance_open_shared(NULL,NULL,&i)==AIOS_REFUSED);
    join(&a,&c);use(&a,&ran);
    CHECK(aios_context_retire(a.p.authority,a.context)==AIOS_OK && leave(&a)==AIOS_OK);
}
static void instance(const char *runtime) {
    aios_profile p;aios_profile_defaults(&p);
    strcpy(p.name,"t");p.host_reserve_bytes=0;p.sample_interval_ns=100000000;p.lanes=2;p.contexts=4;p.sample_validity_ns=UINT64_C(60000000000);
    aios_instance *i;aios_instance_parts a;
    CHECK(aios_instance_open(NULL,&i)==AIOS_INVALID && !i);
    p.lanes=0;CHECK(aios_instance_open(&p,&i)==AIOS_INVALID && !i);p.lanes=2;
    CHECK(aios_instance_open(&p,&i)==AIOS_OK && aios_instance_get(i,&a)==AIOS_OK && a.diagnostics);
    char path[300];struct stat s;
    (void)snprintf(path,sizeof(path),"%s/aios/t.%ld.sock",runtime,(long)getpid());
    CHECK(stat(path,&s)==0 && S_ISSOCK(s.st_mode) && (s.st_mode&0777)==0600);
    aios_drone c;int rc;
    CHECK(aios_instance_wait(NULL,0)==AIOS_INVALID && (rc=aios_instance_wait(i,0),rc==AIOS_BUSY || rc==AIOS_OK));
    MUST(aios_instance_wait(i,UINT64_C(60000000000))==AIOS_OK);
    MUST(aios_context_admit(a.authority,&(aios_context_config){4096},&c)==AIOS_OK);
    int runs=0;aios_request_spec r;memset(&r,0,sizeof(r));r.context=c;r.run=step;r.user=&runs;r.width=1;
    aios_request id;CHECK(aios_async_submit(a.async,&r,&id)==AIOS_OK);
    aios_completion d;CHECK(aios_async_wait(a.async,id,UINT64_C(60000000000),&d)==AIOS_OK && d.outcome==AIOS_TASK_COMPLETED && runs==1);
    /* Outside and inside see the same thing. */
    json *j=ask(path);CHECK(j);
    CHECK(aios_json_path(j,"contexts.resident")->number==1 && aios_json_path(j,"lanes.capacity")->number==2);
    CHECK(aios_json_path(j,"requests.completed")->number==1 && aios_json_path(j,"entitlement.permitted")->number==1);
    CHECK(aios_json_path(j,"accounts.private.reserved")->number==4096 && aios_json_path(j,"pid")->number==getpid());
    CHECK(!strcmp(aios_json_path(j,"version")->text,AIOS_VERSION_STRING));aios_json_free(j);
    static char b[AIOS_DIAGNOSTICS_MAX];size_t n;
    CHECK(aios_diagnostics_snapshot(a.diagnostics,b,sizeof(b),&n)==AIOS_OK && n==strlen(b) && n<AIOS_DIAGNOSTICS_MAX/2);
    CHECK(aios_diagnostics_snapshot(a.diagnostics,b,100,&n)==AIOS_NOMEM && !n);
    /* A second one of that name in this process is refused and leaves the first alone. */
    aios_diagnostics *twin;aios_diagnostics_config dc={.name="t",.authority=a.authority};
    CHECK(aios_diagnostics_create(a.platform,&dc,&twin)==AIOS_BUSY && !twin && (j=ask(path)));aios_json_free(j);
    dc.name="bare";CHECK(aios_diagnostics_create(a.platform,&dc,&twin)==AIOS_OK);
    CHECK(aios_diagnostics_snapshot(twin,b,sizeof(b),&n)==AIOS_OK && strstr(b,"\"pool\":null") && strstr(b,"\"arena\":null"));
    CHECK(aios_diagnostics_destroy(twin)==AIOS_OK);
    dc.name="Bad";CHECK(aios_diagnostics_create(a.platform,&dc,&twin)==AIOS_INVALID);
    /* A client that connects and does nothing does not block the next one for long. */
    struct sockaddr_un u;memset(&u,0,sizeof(u));u.sun_family=AF_UNIX;strcpy(u.sun_path,path);
    int idle=socket(AF_UNIX,SOCK_STREAM,0);CHECK(connect(idle,(struct sockaddr*)&u,sizeof(u))==0);
    CHECK((j=ask(path)));aios_json_free(j);close(idle);
    pthread_t t[4];
    for(int k=0;k<4;k++)MUST(pthread_create(&t[k],NULL,asker,path)==0);
    for(int k=0;k<4;k++)MUST(pthread_join(t[k],NULL)==0);
    CHECK(atomic_load(&asked)==400);
    /* Not while a context is there; afterwards completely. */
    CHECK(aios_instance_close(i,1)==AIOS_BUSY && stat(path,&s)!=0);
    CHECK(aios_context_retire(a.authority,c)==AIOS_OK && aios_instance_close(i,1)==AIOS_OK);
    DIR *dir=opendir(runtime);CHECK(dir);closedir(dir);
    /* No runtime directory, or an unsafe one: works, undiagnosed. */
    CHECK(unsetenv("XDG_RUNTIME_DIR")==0 && aios_instance_open(&p,&i)==AIOS_OK && aios_instance_get(i,&a)==AIOS_OK && !a.diagnostics);
    aios_platform own;
    CHECK(aios_instance_close(i,0)==AIOS_OK && aios_host_platform(&own)==AIOS_OK);
    char open_[300];(void)snprintf(open_,sizeof(open_),"%s/open",runtime);
    CHECK(mkdir(open_,0777)==0 && chmod(open_,0777)==0);
    CHECK(aios_authority_create_lanes(&own,1,&dc.authority)==AIOS_OK);
    dc.name="t";dc.directory=open_;CHECK(aios_diagnostics_create(&own,&dc,&twin)==AIOS_REFUSED);
    CHECK(aios_authority_close(dc.authority)==AIOS_OK && aios_authority_destroy(dc.authority)==AIOS_OK && rmdir(open_)==0);
}
/* Devices of a whole runtime: measured by its control service, told apart in its snapshot,
   and over with it. As many as there may be, with everything they can say. */
static aios_simulated_device large[15];
static void with_devices(void) {
    aios_profile p;aios_profile_defaults(&p);
    strcpy(p.name,"d");p.host_reserve_bytes=0;p.sample_interval_ns=20000000;p.lanes=2;p.contexts=4;p.sample_validity_ns=UINT64_C(60000000000);
    aios_instance *i;aios_instance_parts a;
    static char b[AIOS_DIAGNOSTICS_MAX];size_t n;
    MUST(aios_instance_open(&p,&i)==AIOS_OK && aios_instance_get(i,&a)==AIOS_OK && a.diagnostics);
    CHECK(aios_diagnostics_snapshot(a.diagnostics,b,sizeof(b),&n)==AIOS_OK && strstr(b,"\"devices\":null"));
    for(uint32_t k=0;k<15;k++) {
        aios_simulated_device *x=&large[k];
        memset(x->info.name,'"',sizeof(x->info.name)-1);        /* as long as names get */
        x->info.device_class=AIOS_DEVICE_SIMULATED;x->info.domains=AIOS_DEVICE_DOMAINS;x->info.engines=1;
        for(uint32_t m=0;m<AIOS_DEVICE_DOMAINS;m++)
            x->info.domain[m]=(aios_domain_info){.kind=AIOS_DOMAIN_DEVICE,.known=AIOS_KNOWN_TOTAL|AIOS_KNOWN_ALIGNMENT,
                .total_bytes=UINT64_C(1)<<50,.alignment=4096};
        x->info.engine[0].kinds=AIOS_OPERATION_COMPUTE;x->operation_ns=1000;
    }
    aios_simulation *sim;aios_backend adapter;aios_devices *d,*again;
    aios_simulation_config sc={.name="fifteen-letters",.device=large,.devices=15,.allocations=8,.queues=8,.operations=8,.threads=a.threads};
    MUST(aios_simulation_create(a.platform,&sc,&sim)==AIOS_OK && aios_simulation_backend(sim,&adapter)==AIOS_OK);
    CHECK(aios_instance_devices(NULL,NULL,&d)==AIOS_INVALID && !d && aios_instance_devices(i,NULL,NULL)==AIOS_INVALID);
    CHECK(aios_instance_devices(i,NULL,&d)==AIOS_OK && aios_instance_devices(i,NULL,&again)==AIOS_OK && d==again);
    aios_device_limits l;aios_device_limits_defaults(&l);l.memory_bytes=UINT64_C(1)<<49;l.interval_ns=0;
    uint32_t found;
    MUST(aios_devices_attach(d,&adapter,&l,&found)==AIOS_OK && found==15);
    aios_device id[16];aios_device_status s;
    MUST(aios_devices_list(d,id,16,&found)==AIOS_OK && found==16);
    /* Nobody calls observe here. */
    for(int k=0;k<16;k++)do{MUST(aios_device_get_status(d,id[k],&s)==AIOS_OK);if(!s.live)usleep(1000);}while(!s.live);
    CHECK(aios_diagnostics_snapshot(a.diagnostics,b,sizeof(b),&n)==AIOS_OK && n<AIOS_DIAGNOSTICS_MAX);
    json *j=aios_json_parse(b,n,NULL,0);
    CHECK(j && aios_json_path(j,"devices.count")->number==16);
    uint32_t shown=0;for(const json *e=aios_json_path(j,"devices.list")->child;e;e=e->next)shown++;
    CHECK(shown==12);
    /* Measured, but whether the memory is the system's nobody has said. */
    const json *first=aios_json_path(j,"devices.list")->child->next;
    CHECK(aios_json_path(first,"sample_age_ms") && aios_json_path(first,"sample_age_ms")->number<60000 && !aios_json_path(first,"unified"));
    printf("snapshot of 16 devices with 4 domains each: %zu bytes\n",n);
    aios_json_free(j);
    /* Work on one of them, observed by the thread of the runtime. */
    aios_queue q;aios_queue_info qi;aios_operation o;aios_native f;aios_fence done;aios_fence_result how;
    aios_queue_spec on={.device=id[3],.capacity=2};
    CHECK(aios_queue_create(d,&on,&q)==AIOS_OK && aios_queue_describe(d,q,&qi)==AIOS_OK && aios_fence_create(d,&done)==AIOS_OK);
    aios_operation_spec os={.queue=q,.kind=AIOS_OPERATION_COMPUTE,.fence=done};
    aios_simulated_work w={.duration_ns=1000000};
    CHECK(aios_operation_begin(d,&os,&o)==AIOS_OK && aios_simulation_submit(sim,qi.native,&w,&f)==AIOS_OK);
    CHECK(aios_operation_submitted(d,o,&f,1)==AIOS_OK && aios_fence_wait(d,done,UINT64_C(60000000000),&how)==AIOS_OK);
    CHECK(how.outcome==AIOS_TASK_COMPLETED && aios_fence_release(d,done)==AIOS_OK);
    CHECK(aios_instance_close(i,0)==AIOS_BUSY);                 /* the queue */
    while(aios_queue_destroy(d,q)==AIOS_BUSY)usleep(100);
    CHECK(aios_instance_close(i,0)==AIOS_OK);
    aios_simulation_stats t;CHECK(aios_simulation_get_stats(sim,&t)==AIOS_OK && !t.premature && !t.violations && !t.queues && !t.fences);
    CHECK(aios_simulation_destroy(sim)==AIOS_OK);
}
/* Supervised programs in the same snapshot: here an adapter that has none, and says the
   longest numbers there are, or nothing. */
static int fake_knows,fake_over;
static int fake_start(void *c,const aios_workload_start_info *i,void **process){(void)c;(void)i;*process=&fake_knows;return AIOS_OK;}
static int fake_observe(void *c,void *process,int measure,aios_workload_observation *o) {
    (void)c;(void)process;(void)measure;
    o->state=fake_over?AIOS_PROCESS_OVER:AIOS_PROCESS_RUNNING;o->end=fake_over?AIOS_END_EXIT:AIOS_END_NONE;
    if(fake_knows) {
        o->known=127;o->pid=INT64_MAX;o->tasks=UINT32_MAX;o->memory_kills=0;o->ceiling_bytes=1048576;
        o->current_bytes=o->peak_bytes=o->cached_bytes=o->resident_bytes=UINT64_MAX;
    }
    return AIOS_OK;
}
static int fake_ask(void *c,void *process,uint32_t what){(void)c;(void)process;(void)what;return AIOS_OK;}
static int fake_read(void *c,void *p,uint32_t stream,void *to,uint32_t n,uint32_t *done){(void)c;(void)p;(void)stream;(void)to;(void)n;(void)done;return AIOS_BUSY;}
static int fake_write(void *c,void *p,uint32_t stream,const void *from,uint32_t n,uint32_t *done){(void)c;(void)p;(void)stream;(void)from;(void)n;(void)done;return AIOS_BUSY;}
static int fake_clear(void *c,void *process){(void)c;(void)process;return AIOS_OK;}
static uint32_t entries(const json *j,const char *path) {
    uint32_t n=0;
    for(const json *e=aios_json_path(j,path)->child;e;e=e->next)n++;
    return n;
}
static void with_workloads(void) {
    aios_profile p;aios_profile_defaults(&p);
    strcpy(p.name,"w");p.host_reserve_bytes=0;p.sample_interval_ns=20000000;p.lanes=2;p.contexts=20;p.sample_validity_ns=UINT64_C(60000000000);
    aios_instance *i;aios_instance_parts a;static char b[AIOS_DIAGNOSTICS_MAX];size_t n;
    MUST(aios_instance_open(&p,&i)==AIOS_OK && aios_instance_get(i,&a)==AIOS_OK && aios_instance_wait(i,UINT64_C(10000000000))==AIOS_OK);
    CHECK(aios_diagnostics_snapshot(a.diagnostics,b,sizeof(b),&n)==AIOS_OK && strstr(b,"\"workloads\":null"));
    const aios_workload_adapter adapter={.size=sizeof(adapter),.start=fake_start,.observe=fake_observe,.ask=fake_ask,.read=fake_read,.write=fake_write,.clear=fake_clear};
    aios_workloads_config c;aios_workloads_defaults(&c);c.capacity=20;c.links=4;c.payload_bytes=64;c.output_bytes=256;
    aios_workloads *t;aios_workload h[20];
    MUST(aios_workloads_create(a.platform,&c,&adapter,a.authority,&t)==AIOS_OK);
    aios_workload_spec s;memset(&s,0,sizeof(s));
    s.name="a-name-of-thirty-two-characters-";s.reserve_bytes=1048576;s.links=4;s.ready_ns=UINT64_C(60000000000);s.stop=AIOS_STOP_BY_SIGNAL;
    for(int k=0;k<4;k++)s.link[k]=(aios_link_config){1,64,0};
    /* The first is not measured and says nothing of itself: that is not zero. */
    for(int k=0;k<20;k++) {
        fake_knows=k>0;if(k)s.declared_bytes=UINT64_MAX;
        MUST(aios_workload_register(t,&s,&h[k])==AIOS_OK && aios_workload_admit(t,h[k])==AIOS_OK);
        if(k<15)MUST(aios_workload_start(t,h[k],NULL)==AIOS_OK && aios_workload_step(t,h[k],NULL)==AIOS_OK);
    }
    CHECK(aios_diagnostics_snapshot(a.diagnostics,b,sizeof(b),&n)==AIOS_OK && n<AIOS_DIAGNOSTICS_MAX);
    json *j=aios_json_parse(b,n,NULL,0);
    CHECK(j && aios_json_path(j,"workloads.count")->number==20 && aios_json_path(j,"workloads.active")->number==20);
    CHECK(aios_json_path(j,"workloads.reserved_bytes")->number==20*1048576 && aios_json_path(j,"workloads.starts")->number==15);
    const uint32_t alone=entries(j,"workloads.list");
    CHECK(alone>=8 && alone<=12);
    const json *first=aios_json_path(j,"workloads.list")->child;
    static const char *const unknown[]={"pid","ceiling_bytes","current_bytes","peak_bytes","cached_bytes","resident_bytes","declared_bytes","tasks","code"};
    for(unsigned k=0;k<sizeof(unknown)/sizeof(unknown[0]);k++)CHECK(aios_json_path(first,unknown[k])->type==JSON_NULL);
    CHECK(!strcmp(aios_json_path(first,"state")->text,"running") && !strcmp(aios_json_path(first,"charge")->text,"held"));
    CHECK(entries(first,"links")==4 && !strcmp(aios_json_path(first->next,"name")->text,s.name));
    CHECK(aios_json_path(first->next,"ceiling_bytes")->number==1048576 && aios_json_path(first->next,"current_bytes")->number>1e19);
    aios_json_free(j);
    /* With as many devices as may be: some of both. */
    aios_devices *d;aios_device id[16];uint32_t found;aios_device_status now;
    aios_simulation *sim;aios_backend backend;aios_device_limits l;aios_device_limits_defaults(&l);l.memory_bytes=UINT64_C(1)<<49;l.interval_ns=0;
    aios_simulation_config sc={.name="fifteen-letters",.device=large,.devices=15,.allocations=1,.queues=1,.operations=1,.threads=a.threads};
    MUST(aios_simulation_create(a.platform,&sc,&sim)==AIOS_OK && aios_simulation_backend(sim,&backend)==AIOS_OK);
    MUST(aios_instance_devices(i,NULL,&d)==AIOS_OK && aios_devices_attach(d,&backend,&l,&found)==AIOS_OK && aios_devices_list(d,id,16,&found)==AIOS_OK);
    for(int k=0;k<16;k++)do{MUST(aios_device_get_status(d,id[k],&now)==AIOS_OK);if(!now.live)usleep(1000);}while(!now.live);
    CHECK(aios_diagnostics_snapshot(a.diagnostics,b,sizeof(b),&n)==AIOS_OK && n<AIOS_DIAGNOSTICS_MAX);
    j=aios_json_parse(b,n,NULL,0);
    CHECK(j && entries(j,"devices.list")>=4 && entries(j,"workloads.list")>=3 && aios_json_path(j,"control"));
    printf("snapshot of 16 devices and 20 workloads: %zu bytes, %u and %u of them listed; without devices %u\n",n,entries(j,"devices.list"),
           entries(j,"workloads.list"),alone);
    aios_json_free(j);
    /* The runtime does not end before its workloads and their table. */
    CHECK(aios_workloads_destroy(t)==AIOS_BUSY && aios_instance_close(i,0)==AIOS_BUSY);
    fake_over=1;
    for(int k=0;k<20;k++) {
        if(k<15)MUST(aios_workload_step(t,h[k],NULL)==AIOS_OK);
        MUST(aios_workload_retire(t,h[k])==AIOS_OK);
    }
    CHECK(aios_instance_close(i,0)==AIOS_BUSY && aios_workloads_destroy(t)==AIOS_OK && aios_instance_close(i,0)==AIOS_OK);
    CHECK(aios_simulation_destroy(sim)==AIOS_OK);
}
/* Other languages repeat these by hand (examples/rust_consumer). */
static void layout(void) {
    CHECK(sizeof(aios_profile)==168 && offsetof(aios_profile,lanes)==36 && offsetof(aios_profile,arena_bytes)==72);
    CHECK(offsetof(aios_profile,diagnostics)==148 && offsetof(aios_profile,reserved_cores)==152);
    CHECK(sizeof(aios_request_spec)==144 && sizeof(aios_completion)==56 && sizeof(aios_lane_view)==96);
    CHECK(sizeof(aios_tuning)==40 && offsetof(aios_tuning,spin_ns)==8 && offsetof(aios_tuning,trim_after_ns)==32);
    CHECK(sizeof(aios_instance_parts)==13*sizeof(void*) && offsetof(aios_instance_parts,authority)==2*sizeof(void*));
}
int main(void) {
    char runtime[]="/tmp/aios-test-XXXXXX";
    CHECK(mkdtemp(runtime) && setenv("XDG_RUNTIME_DIR",runtime,1)==0);
    CHECK(!strcmp(aios_version(),AIOS_VERSION_STRING) && aios_abi_version()==AIOS_ABI_VERSION);
    layout();reader();profiles();with_devices();with_workloads();placed();instance(runtime);together();
    char d[64];(void)snprintf(d,sizeof(d),"%s/aios",runtime);
    CHECK(rmdir(d)==0 && rmdir(runtime)==0);           /* nothing left in it */
    SUITE_END("service");
    return 0;
}
