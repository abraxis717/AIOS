/* JSON reader, profiles, whole instances and the diagnostics socket. */
#define _GNU_SOURCE
#include "support/aios_test.h"
#include "aios/instance.h"
#include "aios/version.h"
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
    layout();reader();profiles();instance(runtime);together();
    char d[64];(void)snprintf(d,sizeof(d),"%s/aios",runtime);
    CHECK(rmdir(d)==0 && rmdir(runtime)==0);           /* nothing left in it */
    SUITE_END("service");
    return 0;
}
