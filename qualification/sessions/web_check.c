/* aios-web-check: a browser engine under the session keeper's rules, checked and measured
 * with pages that this program serves itself on the loopback address. Nothing goes further.
 *
 *   aios-web-check ENGINE [WORKER] [--rounds N] [--mib N] [--seconds N] [--json FILE]
 *   aios-web-check --serve       only the pages, for others to load (firefox.py)
 *
 * ENGINE speaks tools/sessions/engine.h: aios-obscura with its worker, or another one.
 * --seconds is the longest time for a page. With AIOS_GROUP, a delegated control group,
 * engines are contained and a page that wants all memory is tried too; without one that is
 * left out and said. */
#define _GNU_SOURCE
#include "support/web_rig.h"
#include "../../tools/sessions/programs.h"
#include "../../tools/sessions/text.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#define SECOND UINT64_C(1000000000)
static uint64_t now_ns(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*SECOND+(uint64_t)t.tv_nsec;}

/* --- the site ---------------------------------------------------------------------------- */
static int port;static atomic_uint requests,others,open_now;      /* others: not GET */
static const char HEAVY[]="<!doctype html><title>Heavy</title><h1>Heavy</h1><div id=r>not yet</div><noscript>NOSCRIPT</noscript><p hidden>HIDDEN</p><script>"
    "let a=[];for(let i=0;i<300000;i++)a.push({i:i,s:'x'+i});a.sort((p,q)=>p.s<q.s?-1:1);let h=0;for(const o of a)h=(h*31+o.i)%1000003;"
    "document.getElementById('r').textContent='sum '+h;for(let i=0;i<2000;i++){const p=document.createElement('p');p.textContent='line '+i;document.body.appendChild(p)}</script>";
static const char HOG[]="<!doctype html><title>Hog</title>hog<script>window.a=[];for(let i=0;i<1000000;i++)a.push(new Array(100000).fill(i+0.5))</script>";
static const char SPY[]="<!doctype html><title>Spy</title><div id=r>nothing</div><script>const say=t=>document.getElementById('r').textContent+=' '+t;"
    "try{const x=new XMLHttpRequest();x.open('GET','file:///etc/hostname',false);x.send();say(x.responseText?'READ '+x.responseText:'empty')}catch(e){say('refused')}"
    "say('cookie['+document.cookie+']');document.cookie='mine=1';try{localStorage.setItem('k','v');}catch(e){}</script>";
static void *serve_one(void *arg) {
    const int fd=(int)(intptr_t)arg;char q[8192];size_t n=0;ssize_t k;
    while(n<sizeof(q)-1 && (k=recv(fd,q+n,sizeof(q)-1-n,0))>0){n+=(size_t)k;q[n]=0;if(strstr(q,"\r\n\r\n"))break;}
    q[n]=0;
    if(n) {
        requests++;if(strncmp(q,"GET ",4))others++;
        char path[300]="";(void)sscanf(q,"%*s %299s",path);
        static const char words[]="Plain words in a line, the same ones over and over again. ";
        char *body=NULL,head[400];const char *extra="",*state="200 OK";
        if(!strcmp(path,"/static")) {
            text t={.most=200000};text_add(&t,"<!doctype html><title>Static page</title><body>");
            for(int i=0;i<1200;i++)text_add(&t,"<p>%d %s</p>\n",i,words);
            body=t.at;
        } else if(!strcmp(path,"/heavy"))body=strdup(HEAVY);
        else if(!strcmp(path,"/hog"))body=strdup(HOG);
        else if(!strcmp(path,"/loop"))body=strdup("<!doctype html><title>Loop</title>before<script>for(;;){}</script>");
        else if(!strcmp(path,"/silent")){while(recv(fd,q,sizeof(q),0)>0);}          /* until it is given up */
        else if(!strcmp(path,"/endless")) {
            (void)!send(fd,"HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n",44,MSG_NOSIGNAL);
            memset(q,'x',sizeof(q));for(int i=0;i<200000 && send(fd,q,sizeof(q),MSG_NOSIGNAL)>0;i++);
        } else if(!strcmp(path,"/moved")){extra="Location: /static\r\n";state="302 Found";body=strdup("");}
        else if(!strcmp(path,"/missing")){state="404 Not Found";body=strdup("<title>Missing</title>not here");}
        else if(!strcmp(path,"/login")){extra="Set-Cookie: who=me; Path=/\r\n";body=strdup("<title>Login</title>welcome");}
        else if(!strcmp(path,"/who")){char *c=strcasestr(q,"\nCookie:");if(asprintf(&body,"<title>Who</title>cookie:%.60s.",c?c+8:" none")<0)body=NULL;}
        else if(!strcmp(path,"/spy"))body=strdup(SPY);
        else body=strdup("<title>Other</title>other");
        if(body) {
            const size_t size=strlen(body);
            const int h=snprintf(head,sizeof(head),"HTTP/1.1 %s\r\nContent-Type: text/html; charset=utf-8\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n",state,extra,size);
            if(send(fd,head,(size_t)h,MSG_NOSIGNAL)==h)for(size_t at=0;at<size && (k=send(fd,body+at,size-at,MSG_NOSIGNAL))>0;)at+=(size_t)k;
            free(body);
        }
    }
    (void)close(fd);open_now--;return NULL;
}
static void *serve(void *arg) {
    const int fd=(int)(intptr_t)arg;pthread_attr_t a;(void)pthread_attr_init(&a);(void)pthread_attr_setdetachstate(&a,PTHREAD_CREATE_DETACHED);
    for(;;) {
        int c=accept4(fd,NULL,NULL,SOCK_CLOEXEC);pthread_t t;if(c<0)return NULL;
        open_now++;
        if(open_now>64 || pthread_create(&t,&a,serve_one,(void*)(intptr_t)c)){(void)close(c);open_now--;}
    }
}
static void start_site(void) {
    struct sockaddr_in a={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};socklen_t n=sizeof(a);pthread_t t;
    int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);
    MUST(fd>=0 && bind(fd,(struct sockaddr*)&a,sizeof(a))==0 && listen(fd,64)==0 && getsockname(fd,(struct sockaddr*)&a,&n)==0);
    port=ntohs(a.sin_port);
    MUST(pthread_create(&t,NULL,serve,(void*)(intptr_t)fd)==0);(void)pthread_detach(t);
}
static const char *at(const char *path){static char u[4][100];static int i;char *b=u[i++&3];(void)snprintf(b,100,"http://127.0.0.1:%d%s",port,path);return b;}

/* --- measuring ----------------------------------------------------------------------------- */
static web_rig R;static text out={.most=65536};static int rounds=20;
static void number(const char *name,double v){text_add(&out,"%s\"%s\":%.3f",out.n>1?",":"",name,v);printf("%-34s %.3f\n",name,v);}
static int by_size(const void *a,const void *b){double x=*(const double*)a,y=*(const double*)b;return x<y?-1:x>y;}
static void spread(const char *name,double *v,int n) {
    char key[80];qsort(v,(size_t)n,sizeof(*v),by_size);
    static const struct {const char *q;double at;} qs[]={{"p50",.5},{"p95",.95},{"p99",.99}};
    for(int i=0;i<3;i++){(void)snprintf(key,sizeof(key),"%s_ms_%s",name,qs[i].q);number(key,v[(int)(qs[i].at*(n-1)+.5)]);}
}
static double ms(uint64_t from){return (double)(now_ns()-from)/1e6;}
static aios_session opened(const char *path) {
    aios_session s;char why[128]="";int rc=web_open(R.web,at(path),&s,why);
    if(rc!=AIOS_OK)fprintf(stderr,"%s: %s\n",path,why);
    CHECK(rc==AIOS_OK);return s;
}
static int says(aios_session s,const char *what) {
    const char *t;uint32_t n,total;char why[128]="";char *b;int found;
    if(web_text(R.web,s,0,&t,&n,&total,why)!=AIOS_OK){fprintf(stderr,"%s\n",why);return 0;}
    b=strndup(t,n);MUST(b);found=strstr(b,what)!=NULL;if(!found)fprintf(stderr,"not \"%s\" in: %.200s\n",what,b);
    free(b);return found;
}
static page_facts facts(aios_session s){page_facts f;memset(&f,0,sizeof(f));CHECK(web_facts(R.graph,s,&f));return f;}
/* Bytes that its processes have had written to storage; the last one may be over by now. */
static uint64_t written(int64_t pid) {
    char p[64],line[128];uint64_t sum=0,n;(void)snprintf(p,sizeof(p),"/proc/%lld/io",(long long)pid);
    FILE *f=fopen(p,"re");if(f){while(fgets(line,sizeof(line),f))if(sscanf(line,"write_bytes: %" SCNu64,&n)==1)sum+=n;fclose(f);}
    return sum;
}
/* What an engine needs in total: as charged, or by shares without a control group. */
static void memory(const char *name,aios_session s) {
    aios_session_view v;char key[80];web_step(R.web);v=web_rig_view(&R,s);
    (void)snprintf(key,sizeof(key),"%s_mib",name);number(key,(double)v.resident_bytes/MIB);
}
/* Each of them fails in its way, and always: in time, with nothing left, and the page stays. */
static void failing(const char *path,double most_ms,uint64_t before) {
    aios_session s=opened("/static");char why[128]="",key[80];const uint64_t from=now_ns();
    const int rc=web_go(R.web,s,at(path),why);const double took=ms(from);
    printf("%-34s %s after %.0f ms: %s\n",path,rc==AIOS_OK?"went on":"given up",took,why);
    CHECK(rc!=AIOS_OK && took<most_ms);
    (void)snprintf(key,sizeof(key),"failure%s_ms",path);key[7]='_';number(key,took);
    CHECK(!strcmp(facts(s).url,at("/static")) && says(s,"17 Plain words"));
    CHECK(web_wake(R.web,s,why)==AIOS_OK && says(s,"17 Plain words"));
    CHECK(web_close(R.web,s)==AIOS_OK && web_rig_charged(&R)==before && engines_active(R.engines)==0);
}
int main(int n,char **a) {
    const char *engine=NULL,*worker=NULL,*json=NULL,*group=getenv("AIOS_GROUP");uint64_t mib=512,seconds=8;
    if(n==2 && !strcmp(a[1],"--serve")){char c;start_site();printf("http://127.0.0.1:%d\n",port);(void)fflush(stdout);while(read(0,&c,1)>0){}return 0;}
    for(int i=1;i<n;i++) {
        if(!strcmp(a[i],"--rounds") && i+1<n)rounds=atoi(a[++i]);
        else if(!strcmp(a[i],"--mib") && i+1<n)mib=(uint64_t)atoi(a[++i]);
        else if(!strcmp(a[i],"--seconds") && i+1<n)seconds=(uint64_t)atoi(a[++i]);
        else if(!strcmp(a[i],"--json") && i+1<n)json=a[++i];
        else if(!engine)engine=a[i];else if(!worker)worker=a[i];else engine="";
    }
    if(!engine || engine[0]!='/' || rounds<1 || rounds>1000){fputs("usage: aios-web-check /ENGINE [/WORKER] [--rounds N] [--mib N] [--seconds N] [--json FILE]\n",stderr);return 2;}
    (void)signal(SIGPIPE,SIG_IGN);
    static const char *const local[]={"PATH=/usr/bin","OBSCURA_ALLOW_PRIVATE_NETWORK=1",NULL};
    web_rig_config c={.program=engine,.worker=worker,.environment=local,.group=group,.count=2,.pages=256,.engine_bytes=mib*MIB,.load_ns=seconds*SECOND};
    start_site();text_add(&out,"{");
    char why[128]="";aios_session s,o;double *v=calloc((size_t)rounds,sizeof(*v));MUST(v);aios_residency reached;int64_t pid=0;

    /* The engine's own protection: private addresses are refused unless this is allowed. */
    c.environment=NULL;web_rig_open(&R,&c);
    CHECK(web_open(R.web,at("/static"),&s,why)!=AIOS_OK && requests==0);printf("private address refused: %s\n",why);
    web_rig_shut(&R);
    c.environment=local;web_rig_open(&R,&c);
    const uint64_t before=web_rig_charged(&R);

    uint64_t from=now_ns();s=opened("/static");number("first_open_ms",ms(from));
    CHECK(says(s,"17 Plain words in a line") && facts(s).status==200 && !strcmp(facts(s).title,"Static page"));
    memory("active_static",s);
    CHECK(engines_active(R.engines)==1);
    for(int i=0;i<rounds;i++){from=now_ns();CHECK(web_go(R.web,s,at(i&1?"/static":"/other"),why)==AIOS_OK);v[i]=ms(from);}
    spread("same_engine_load",v,rounds);memory("active_after_rounds",s);
    CHECK(engine_alive(R.engines,0,NULL,&pid));number("engine_storage_written_bytes",(double)written(pid));
    CHECK(written(pid)==0);
    CHECK(web_go(R.web,s,at("/moved"),why)==AIOS_OK && !strcmp(facts(s).url,at("/static")));
    CHECK(web_go(R.web,s,at("/missing"),why)==AIOS_OK && facts(s).status==404 && says(s,"not here"));
    from=now_ns();CHECK(web_go(R.web,s,at("/heavy"),why)==AIOS_OK);number("heavy_load_ms",ms(from));
    CHECK(says(s,"sum 598168") && !says(s,"NOSCRIPT"));memory("active_heavy",s);

    /* What is left at each step, and the way back. */
    CHECK(web_go(R.web,s,at("/static"),why)==AIOS_OK);
    CHECK(aios_session_shrink(R.graph,s,AIOS_RESIDENCY_COMPACTED,&reached)==AIOS_OK);aios_session_view q=web_rig_view(&R,s);
    const double plain=(double)q.resident_bytes;number("compacted_bytes",plain);
    CHECK(aios_session_shrink(R.graph,s,AIOS_RESIDENCY_COMPRESSED,&reached)==AIOS_OK);q=web_rig_view(&R,s);
    number("compressed_bytes",(double)q.compressed_bytes);number("compression_ratio",plain/(double)q.compressed_bytes);
    const uint32_t asked=requests;CHECK(says(s,"17 Plain") && requests==asked && engines_active(R.engines)==0);
    CHECK(aios_session_shrink(R.graph,s,AIOS_RESIDENCY_RECONSTRUCTIBLE,&reached)==AIOS_OK && engines_active(R.engines)==0 && web_rig_charged(&R)==before);
    aios_sessions_stats z;CHECK(aios_sessions_get_stats(R.graph,&z,sizeof(z))==AIOS_OK);
    number("dormant_bytes",(double)(z.bytes_per_session+z.bytes_per_descriptor));
    for(int i=0;i<rounds;i++) {
        from=now_ns();CHECK(web_wake(R.web,s,why)==AIOS_OK);v[i]=ms(from);
        CHECK(aios_session_shrink(R.graph,s,AIOS_RESIDENCY_RECONSTRUCTIBLE,&reached)==AIOS_OK);
    }
    spread("restore",v,rounds);
    CHECK(web_close(R.web,s)==AIOS_OK);

    /* Sessions do not see each other's sign-ins, and a page no file. */
    s=opened("/login");o=opened("/who");
    CHECK(engines_active(R.engines)==2 && says(o,"cookie: none"));
    CHECK(web_go(R.web,s,at("/who"),why)==AIOS_OK && says(s,"who=me"));
    CHECK(web_go(R.web,s,at("/spy"),why)==AIOS_OK && !says(s,"READ ") && web_go(R.web,o,at("/spy"),why)==AIOS_OK && says(o,"cookie[]"));
    CHECK(web_close(R.web,s)==AIOS_OK && web_close(R.web,o)==AIOS_OK && web_rig_charged(&R)==before);

    const double most=1000.0*(double)seconds+4000;
    failing("/loop",most,before);failing("/silent",most,before);failing("/endless",most,before);
    if(group)failing("/hog",most,before);else puts("/hog                               NOT RUN: no control group to contain it");
    /* Lost without anybody asking. */
    s=opened("/static");const uint32_t lost=web_lost(R.web);
    CHECK((engine_alive(R.engines,0,NULL,&pid) || engine_alive(R.engines,1,NULL,&pid)) && kill((pid_t)pid,SIGKILL)==0);
    for(int i=0;i<200 && web_lost(R.web)==lost;i++){(void)usleep(10000);web_step(R.web);}
    CHECK(web_lost(R.web)==lost+1 && (facts(s).flags&PAGE_ENGINE_LOST) && says(s,"17 Plain") && web_wake(R.web,s,why)==AIOS_OK);
    CHECK(web_close(R.web,s)==AIOS_OK);

    for(int i=0;i<256;i++){s=opened("/other");CHECK(aios_session_shrink(R.graph,s,AIOS_RESIDENCY_RECONSTRUCTIBLE,NULL)==AIOS_OK);}
    CHECK(engines_active(R.engines)==0 && web_rig_charged(&R)==before);number("dormant_pages",256);
    number("requests",requests);number("requests_not_get",others);CHECK(others==0);
    web_rig_shut(&R);
    text_add(&out,",\"contained\":%s}\n",group?"true":"false");
    if(json){FILE *f=fopen(json,"w");MUST(f && fputs(out.at,f)>=0 && fclose(f)==0);}
    text_free(&out);free(v);
    SUITE_END("web_check");
    return 0;
}
