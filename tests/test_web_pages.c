/* Pages of the session keeper: what is kept of one, limits by memory of the machine, engines
 * that hang, crash and lie, and pages that become smaller and come back. The browser engine is
 * a program of the tests; nothing goes over a network. */
#define _GNU_SOURCE
#include "support/aios_test.h"
#include "../tools/sessions/text.h"
#include "../tools/sessions/volatile.h"
#include "support/web_rig.h"
#include <dirent.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The reason is printed where a check depends on what was said. */
#define CHECK_MSG(x,text) do {const int good_=(x);if(!good_)fprintf(stderr,"%s\nsaid: %s\n",#x,text);CHECK(good_);} while(0)

static uint32_t entries(const char *directory) {
    DIR *d=opendir(directory);uint32_t n=0;MUST(d);while(readdir(d))n++;
    closedir(d);return n;
}
static void rest(int ms){struct timespec t={ms/1000,ms%1000*1000000L};nanosleep(&t,NULL);}

static void test_facts(void) {
    static const char *const good[]={"http://a","https://example.org/x?y=1#z","http://10.0.0.1:8080/","https://[::1]/a"};
    static const char *const bad[]={"","ftp://a/","file:///etc/passwd","javascript:alert(1)","http://","http:///x","http://user@host/","http://a b/","https://user:pw@host/",
        "http://a/\n","http://a/\xc3\xa4","data:text/html,x","http://a/\x7f","about:blank"," http://a"};
    for(size_t i=0;i<sizeof(good)/sizeof(*good);i++)CHECK_MSG(page_url_valid(good[i]),good[i]);
    for(size_t i=0;i<sizeof(bad)/sizeof(*bad);i++)CHECK_MSG(!page_url_valid(bad[i]),bad[i]);
    char longest[PAGE_URL+8]="http://a/";memset(longest+9,'x',sizeof(longest)-9);longest[PAGE_URL]=0;CHECK(page_url_valid(longest));
    longest[PAGE_URL]='x';longest[PAGE_URL+1]=0;CHECK(!page_url_valid(longest));
    CHECK(!page_url_valid(NULL));
    page_facts f,g;memset(&f,0,sizeof(f));unsigned char d[2048];
    strcpy(f.url,"https://example.org/a");strcpy(f.title,"Ein Titel: \xc3\xa4");strcpy(f.account,"work");f.position=77;f.status=404;f.flags=PAGE_FORMS;
    const uint32_t n=page_write(&f,d,sizeof(d));CHECK(n>0 && n<sizeof(f));
    CHECK(page_read(d,n,&g) && !memcmp(&f,&g,sizeof(f)));
    char host_[64];page_host(f.url,host_,sizeof(host_));CHECK(!strcmp(host_,"example.org"));
    CHECK(!page_write(&f,d,10));
    /* Not one: every shorter one, and any with a changed byte that still reads gives valid facts. */
    CHECK(page_write(&f,d,sizeof(d))==n);
    int read=0;
    for(uint32_t k=0;k<n;k++)read+=page_read(d,k,&g);
    CHECK(read==0);
    int wrong=0;
    for(uint32_t k=0;k<n;k++)for(int bit=0;bit<8;bit++){d[k]^=(unsigned char)(1<<bit);if(page_read(d,n,&g))wrong+=!page_url_valid(g.url) || memchr(g.title,0,sizeof(g.title))==NULL;d[k]^=(unsigned char)(1<<bit);}
    CHECK(wrong==0);
}
static void test_text(void) {
    char a[]="ok\x1b[2J\n\t\xc3\xa4\xff\xc2\x9b\x7f";const size_t n=strlen(a);
    text_clean(a,n,1);CHECK(!strcmp(a,"ok?[2J\n\t\xc3\xa4????"));
    text_clean(a,n,0);CHECK(!strchr(a,'\n') && !strchr(a,'\t'));
    CHECK(text_cut("a\xc3\xa4",3,2)==1 && text_cut("a\xc3\xa4",3,3)==3 && text_cut("abc",3,9)==3);
    text t={.most=64};
    text_quote(&t,"k","a\"\\\n\x01",5);CHECK(t.at && !strcmp(t.at,"\"k\":\"a\\\"\\\\\\n?\""));
    for(int i=0;i<20;i++)text_add(&t,"12345678");
    CHECK(t.full && t.n<=64);
    text_free(&t);
}
/* The limits for machines of several sizes: they fit into it, whole reserve left alone. */
static void test_policy(void) {
    static const struct {uint64_t mib,graphics;} m[]={{3800,256},{7700,512},{15800,512},{64000,512}};
    keeper_policy p,before;memset(&before,0,sizeof(before));
    for(int i=0;i<4;i++) {
        CHECK(keeper_policy_for(m[i].mib*MIB,m[i].graphics*MIB,&p)==AIOS_OK);
        printf("policy %5llu MiB: %u engines of %llu MiB, store %llu MiB, together %llu MiB, emergency %llu MiB\n",(unsigned long long)m[i].mib,p.engines,
            (unsigned long long)(p.engine_bytes/MIB),(unsigned long long)(p.store_bytes/MIB),(unsigned long long)(p.limit_bytes/MIB),(unsigned long long)(p.emergency_bytes/MIB));
        CHECK(p.engines>=1 && p.engines<=ENGINES_MAX && p.engine_bytes>=256*MIB);
        CHECK(p.limit_bytes+p.emergency_bytes+p.graphics_bytes<=p.usable_bytes/2);
        CHECK(p.engines*p.engine_bytes+p.store_bytes<p.limit_bytes);
        CHECK(p.engines>=before.engines && p.engine_bytes>=before.engine_bytes && p.store_bytes>=before.store_bytes && p.sessions>=before.sessions);
        CHECK(p.sessions/2>=256);
        aios_setup s;CHECK(aios_setup_defaults(&s,sizeof(s))==AIOS_OK);
        keeper_policy_apply(&p,&s);CHECK(s.memory.usable_bytes==p.usable_bytes);
        before=p;
    }
    CHECK(keeper_policy_for(700*MIB,0,&p)==AIOS_INVALID);
    storage v=storage_of("/proc",0);CHECK(v.known && !v.memory && !storage_volatile(v));
    CHECK(!storage_of("/nowhere/at/all",0).known);
    v=storage_of("/dev/shm",0);
    if(!strcmp(v.kind,"tmpfs"))CHECK(storage_volatile(v) && !storage_volatile(storage_of("/dev/shm",1)) && !storage_volatile(storage_of("/dev/shm",-1)));
}

/* --- with engines ------------------------------------------------------------------------- */
#define graph rig.graph
#define eng rig.engines
#define w rig.web
static web_rig rig;static const char *program,*group;
static void open_all(uint32_t count,uint32_t pages) {
    web_rig_open(&rig,&(web_rig_config){.program=program,.group=group,.count=count,.pages=pages,.engine_bytes=64*MIB,.load_ns=UINT64_C(700000000)});
}
static void shut_all(void){web_rig_shut(&rig);}
static uint64_t charged(void){return web_rig_charged(&rig);}
static aios_session_view view(aios_session s){return web_rig_view(&rig,s);}
static page_facts facts(aios_session s){page_facts f;memset(&f,0,sizeof(f));CHECK(web_facts(graph,s,&f));return f;}
static char *read_all(aios_session s,uint32_t *total) {
    const char *t;uint32_t n,at=0;char why[128]="";char *all=calloc(1,400000);MUST(all);
    do {
        if(web_text(w,s,at,&t,&n,total,why)!=AIOS_OK){CHECK_MSG(0,why);break;}
        MUST(at+n<400000);memcpy(all+at,t,n);at+=n;
    } while(n && at<*total);
    CHECK(at==*total);return all;
}
static void test_life(void) {
    aios_session s,other;char why[128]="";uint32_t total;const uint64_t before=charged();aios_residency r;
    CHECK(web_open(w,"file:///etc/passwd",&s,why)==AIOS_INVALID && why[0]);
    CHECK_MSG(web_open(w,"http://test/plain",&s,why)==AIOS_OK,why);
    aios_session_view v=view(s);CHECK(v.state==AIOS_RESIDENCY_ACTIVE && v.kind==AIOS_SESSION_WEBSITE && v.resident_bytes>100*1024 && !strcmp(v.name,"Page plain"));
    CHECK(engines_active(eng)==1 && charged()>=before+64*MIB);
    char *t=read_all(s,&total);CHECK(strstr(t,"load 1.") && strstr(t,"\xc3\xa4"));free(t);
    /* Another address in the same session, with the same engine. */
    CHECK_MSG(web_go(w,s,"http://test/moved",why)==AIOS_OK,why);CHECK(!strcmp(facts(s).url,"http://test/plain") && engines_active(eng)==1);
    CHECK(web_go(w,s,"http://test/refuse",why)==AIOS_REFUSED && !strcmp(why,"the site says ?[31mno") && engines_active(eng)==0);
    CHECK(!strcmp(facts(s).url,"http://test/plain"));
    t=read_all(s,&total);CHECK(strstr(t,"Text of moved") && engines_active(eng)==0);free(t);
    CHECK(web_go(w,s,"http://test/big/200000",why)==AIOS_OK && facts(s).status==200);
    /* Down the steps. */
    CHECK(aios_session_shrink(graph,s,AIOS_RESIDENCY_COMPACTED,&r)==AIOS_OK && r==AIOS_RESIDENCY_COMPACTED && engines_active(eng)==0);
    v=view(s);CHECK(v.resident_bytes==200000);
    CHECK(aios_session_shrink(graph,s,AIOS_RESIDENCY_COMPRESSED,&r)==AIOS_OK && r==AIOS_RESIDENCY_COMPRESSED);
    v=view(s);CHECK(v.compressed_bytes>0 && v.compressed_bytes<5000 && v.resident_bytes==0);
    CHECK(charged()<before+128*1024);
    /* Reading does not start an engine. */
    t=read_all(s,&total);CHECK(total==200000 && !strncmp(t+199000/34*34,"the quick",9));free(t);
    CHECK(engines_active(eng)==0 && view(s).state==AIOS_RESIDENCY_ACTIVE && facts(s).position>0);
    CHECK_MSG(web_wake(w,s,why)==AIOS_OK,why);CHECK(engines_active(eng)==1);
    CHECK(aios_session_shrink(graph,s,AIOS_RESIDENCY_RECONSTRUCTIBLE,&r)==AIOS_OK && r==AIOS_RESIDENCY_RECONSTRUCTIBLE);
    v=view(s);CHECK(engines_active(eng)==0 && v.resident_bytes==0 && v.compressed_bytes==0 && v.pid==0 && charged()==before);
    const uint32_t position=facts(s).position;CHECK(position>0);
    t=read_all(s,&total);CHECK(total==200000);free(t);
    CHECK(engines_active(eng)==1 && view(s).restorations>=2);
    /* What does not get smaller by compression stays as it is. */
    CHECK(web_go(w,s,"http://test/noise/60000",why)==AIOS_OK);
    CHECK(aios_session_shrink(graph,s,AIOS_RESIDENCY_COMPRESSED,&r)!=AIOS_OK || view(s).compressed_bytes<60000);
    t=read_all(s,&total);CHECK(total==60000);free(t);
    CHECK(web_open(w,"http://test/form",&other,why)==AIOS_OK && facts(other).flags==PAGE_FORMS);
    CHECK(web_go(w,other,"http://test/dirt",why)==AIOS_OK);
    t=read_all(other,&total);CHECK(!strpbrk(t,"\x1b\x07\x7f") && strstr(t,"\nthree ") && !strstr(t,"\xc2\x9b"));free(t);
    CHECK(!strpbrk(facts(other).title,"\x1b\x07\n"));
    CHECK_MSG(web_go(w,other,"http://test/big/300000",why)==AIOS_OK,why);CHECK(facts(other).flags==PAGE_TRUNCATED);
    /* Pinned is pinned, also against its own name. */
    CHECK(aios_session_set_flags(graph,other,AIOS_SESSION_PINNED,0)==AIOS_OK);
    CHECK(aios_session_shrink(graph,other,AIOS_RESIDENCY_RECONSTRUCTIBLE,&r)==AIOS_REFUSED && engines_active(eng)>=1);
    CHECK(web_close(w,s)==AIOS_OK && web_close(w,s)==AIOS_STALE && web_close(w,other)==AIOS_OK);
    CHECK(engines_active(eng)==0 && charged()==before);
}
/* Pages take part in pools: more pages than engines. */
static void test_pool(void) {
    aios_session s[6];char why[128]="";const uint64_t before=charged();
    for(int i=0;i<6;i++){CHECK_MSG(web_open(w,"http://test/plain",&s[i],why)==AIOS_OK,why);CHECK(engines_active(eng)<=2);rest(5);}
    CHECK(view(s[5]).state==AIOS_RESIDENCY_ACTIVE && view(s[0]).state==AIOS_RESIDENCY_COMPACTED);
    /* Nobody is asked to go who is pinned: then there is no place. */
    CHECK(aios_session_set_flags(graph,s[4],AIOS_SESSION_PINNED,0)==AIOS_OK && aios_session_set_flags(graph,s[5],AIOS_SESSION_PINNED,0)==AIOS_OK);
    CHECK(web_wake(w,s[0],why)==AIOS_REFUSED && strstr(why,"in use") && view(s[0]).state==AIOS_RESIDENCY_COMPACTED);
    uint32_t total;char *t=read_all(s[0],&total);CHECK(total>10);free(t);            /* its text is still there */
    for(int i=0;i<6;i++)CHECK(web_close(w,s[i])==AIOS_OK);
    CHECK(charged()==before);
}
/* Engines that fail: the page survives, nothing is left behind. */
/* The ledger is shared: whoever is late to its lock has not been refused. */
static atomic_int others;
static void *other_user(void *arg) {
    struct timespec t;aios_reservation r;(void)arg;
    while(atomic_load(&others)) {
        clock_gettime(CLOCK_MONOTONIC,&t);
        if(aios_ledger_reserve(rig.part.ledger,AIOS_MEMORY_RUNTIME_METADATA,NULL,64,(uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec,&r)==AIOS_OK)
            (void)aios_ledger_rollback(rig.part.ledger,&r);
    }
    return NULL;
}
static void test_company(void) {
    aios_session s;char why[128]="";pthread_t t[2];int refused=0;
    CHECK_MSG(web_open(w,"http://test/plain",&s,why)==AIOS_OK,why);
    atomic_store(&others,1);for(int i=0;i<2;i++)CHECK(pthread_create(&t[i],NULL,other_user,NULL)==0);
    for(int i=0;i<300;i++)if(web_go(w,s,"http://test/plain",why)!=AIOS_OK)refused++;
    atomic_store(&others,0);for(int i=0;i<2;i++)CHECK(pthread_join(t[i],NULL)==0);
    CHECK_MSG(!refused,why);
    CHECK(web_close(w,s)==AIOS_OK);
}
static void test_failures(void) {
    aios_session s;char why[128]="";const uint64_t before=charged();uint32_t total;
    static const char *const bad[][2]={{"http://test/hang","too long"},{"http://test/crash","crash"},{"http://test/junk","no sense"},{"http://test/file","no sense"}};
    for(int i=0;i<4;i++) {
        CHECK(web_open(w,bad[i][0],&s,why)!=AIOS_OK);CHECK_MSG(strstr(why,bad[i][1])!=NULL,why);
        CHECK(engines_active(eng)==0 && charged()==before);
    }
    CHECK(web_open(w,"http://test/plain",&s,why)==AIOS_OK);char *t;
    for(int i=0;i<4;i++) {
        CHECK(web_go(w,s,bad[i][0],why)!=AIOS_OK && !strcmp(facts(s).url,"http://test/plain"));
        t=read_all(s,&total);CHECK(strstr(t,"Text of plain"));free(t);
        CHECK_MSG(web_wake(w,s,why)==AIOS_OK,why);
    }
    CHECK(web_go(w,s,"http://test/lie",why)==AIOS_OK);
    /* Restoring that fails leaves the descriptor, and works the next time. */
    CHECK(web_go(w,s,"http://test/plain",why)==AIOS_OK && aios_session_shrink(graph,s,AIOS_RESIDENCY_RECONSTRUCTIBLE,NULL)==AIOS_OK);
    rig.impatient=1;
    CHECK(web_wake(w,s,why)!=AIOS_OK && strstr(why,"memory is short") && view(s).state==AIOS_RESIDENCY_RECONSTRUCTIBLE && !strcmp(facts(s).url,"http://test/plain"));
    rig.impatient=0;
    CHECK(engines_active(eng)==0 && charged()==before);
    CHECK_MSG(web_wake(w,s,why)==AIOS_OK,why);
    /* More memory than it may have: the kernel ends it, and only it. */
    if(group) {
        CHECK(web_go(w,s,"http://test/eat/100",why)!=AIOS_OK);CHECK_MSG(strstr(why,"more memory")!=NULL,why);
        t=read_all(s,&total);CHECK(strstr(t,"Text of plain"));free(t);
        CHECK_MSG(web_wake(w,s,why)==AIOS_OK,why);
    } else puts("NOT RUN: an engine that takes too much memory (no control group)");
    /* It dies while nobody asks anything of it. */
    const uint32_t lost=web_lost(w);
    CHECK(web_go(w,s,"http://test/later",why)==AIOS_OK);
    for(int i=0;i<200 && web_lost(w)==lost;i++){rest(10);web_step(w);}
    CHECK(web_lost(w)==lost+1 && (facts(s).flags&PAGE_ENGINE_LOST) && view(s).state==AIOS_RESIDENCY_COMPACTED && engines_active(eng)==0);
    t=read_all(s,&total);CHECK(strstr(t,"later"));free(t);
    CHECK(web_close(w,s)==AIOS_OK && charged()==before);
}
/* 256 and more that cost nothing but their place. */
static void test_dormant(uint32_t pages) {
    char why[128]="",address[80];aios_session s;const uint64_t before=charged();
    for(uint32_t i=0;i<pages;i++) {
        snprintf(address,sizeof(address),"http://test/page%u",i);
        if(web_open(w,address,&s,why)!=AIOS_OK){CHECK_MSG(0,why);break;}
        CHECK(aios_session_shrink(graph,s,AIOS_RESIDENCY_RECONSTRUCTIBLE,NULL)==AIOS_OK);
    }
    CHECK(web_open(w,"http://test/plain",&s,why)==AIOS_NOMEM && strstr(why,"close one"));
    aios_sessions_stats q;CHECK(aios_sessions_get_stats(graph,&q,sizeof(q))==AIOS_OK);
    CHECK(q.in_state[AIOS_RESIDENCY_RECONSTRUCTIBLE]==pages && engines_active(eng)==0 && charged()==before);
    printf("dormant pages: %u, each %llu bytes of the table and %u of a descriptor's place\n",pages,(unsigned long long)q.bytes_per_session,(unsigned)q.bytes_per_descriptor);
}
int main(void) {
    test_facts();test_text();test_policy();
    group=getenv("AIOS_GROUP");program=getenv("AIOS_WEB_GUEST");
    if(!program)program=AIOS_ENGINE;
    const uint32_t descriptors=entries("/proc/self/fd");
    open_all(2,16);
    test_life();test_pool();test_company();test_failures();
    shut_all();
    open_all(1,256);test_dormant(256);shut_all();
    CHECK(entries("/proc/self/fd")==descriptors);
    SUITE_END("web_pages");
    return 0;
}
