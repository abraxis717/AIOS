#include "web.h"
#include "text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define PIECE 32768u
typedef struct {
    int kind,used;
    aios_session id;
    uint32_t engine;                   /* its place and 1; 0: none */
    aios_session process;              /* in the graph, while there is an engine */
    char *text;uint32_t bytes;
    aios_reservation held;             /* for the text */
    page_facts *news;                  /* learned during a call of the table, which holds the
                                          descriptor still until the call is over */
} page;
struct web {
    web_config c;
    aios_sessions *t;
    page *pages;
    aios_session browser;int has_browser;
    int live;                          /* whether what is woken now is to get an engine */
    uint32_t lost;
    char why[128];
};
web *web_make(const web_config *c) {
    web *w=calloc(1,sizeof(*w));if(!w)return NULL;
    w->c=*c;w->pages=calloc(c->pages,sizeof(page));
    if(!w->pages){free(w);return NULL;}
    return w;
}
void web_use(web *w,aios_sessions *t){w->t=t;}
int web_facts(aios_sessions *t,aios_session s,page_facts *f) {
    char d[2048];uint32_t n;
    return aios_session_descriptor(t,s,d,sizeof(d),&n)==AIOS_OK && page_read(d,n,f);
}
static int keep_facts(web *w,aios_session s,const page_facts *f) {
    char d[2048],name[PAGE_TITLE+PAGE_URL+4];uint32_t n=page_write(f,d,sizeof(d));
    if(!n)return AIOS_INTERNAL;
    int rc=aios_session_describe(w->t,s,d,n);
    if(f->title[0])(void)snprintf(name,sizeof(name),"%s",f->title);else page_host(f->url,name,sizeof(name));
    name[text_cut(name,strlen(name),AIOS_SESSION_NAME)]=0;
    (void)aios_session_rename(w->t,s,name);
    return rc;
}
static void settle(web *w,page *p) {
    if(p->news && keep_facts(w,p->id,p->news)!=AIOS_BUSY){free(p->news);p->news=NULL;}
}
/* The text is memory of the keeper's and counts as such. */
static void forget_text(web *w,page *p) {
    if(!p->text)return;
    free(p->text);p->text=NULL;p->bytes=0;
    (void)aios_ledger_release(w->c.ledger,&p->held);
}
static int reserve(web *w,uint64_t bytes,aios_reservation *r) {
    int rc;uint64_t now;
    /* Stale: another thread has shown the ledger a later time since. That is no refusal. */
    do {
        rc=w->c.platform->monotonic_ns(w->c.platform->context,&now);
        if(rc==AIOS_OK)rc=aios_ledger_reserve(w->c.ledger,AIOS_MEMORY_RUNTIME_METADATA,NULL,bytes,now,r);
    } while(rc==AIOS_STALE);
    return rc;
}
/* Room for as much text as there may be, before anything is asked for: what has been loaded is
   not thrown away for want of it. */
static int room_for_text(web *w,aios_reservation *r) {
    uint64_t until=0;int rc;
    while((rc=reserve(w,w->c.text_bytes+1,r))==AIOS_REFUSED && engine_patient(w->c.engines,&until,w->why));
    if(rc!=AIOS_OK && rc!=AIOS_REFUSED)(void)snprintf(w->why,sizeof(w->why),"no room in memory for its text (%d)",rc);
    return rc;
}
/* most: what room_for_text gave, or NULL. */
static int keep_text(web *w,page *p,char *text,uint32_t bytes,aios_reservation *most) {
    aios_reservation r;
    /* Usually less is enough. If not even that is given now, it stays with what it has. */
    int rc=reserve(w,(uint64_t)bytes+1,&r);
    if(rc!=AIOS_OK && !most)return rc;
    if(rc!=AIOS_OK)r=*most;else if(most)(void)aios_ledger_rollback(w->c.ledger,most);
    rc=aios_ledger_commit(w->c.ledger,&r);
    if(rc!=AIOS_OK){(void)aios_ledger_rollback(w->c.ledger,&r);return rc;}
    forget_text(w,p);
    p->text=text;p->bytes=bytes;p->held=r;
    return AIOS_OK;
}
static void end_engine(web *w,page *p) {
    if(!p->engine)return;
    engine_stop(w->c.engines,p->engine-1);p->engine=0;
    (void)aios_session_retire(w->t,p->process);
}
/* The process in the graph, so that others can see what belongs to what. */
static void show_process(web *w,page *p,aios_session s) {
    int64_t pid=0;uint64_t started=0;aios_session_link l;
    (void)engine_alive(w->c.engines,p->engine-1,NULL,&pid);
    aios_session_spec q;memset(&q,0,sizeof(q));q.size=sizeof(q);q.kind=AIOS_SESSION_PROCESS;q.name="browser engine";
    if(aios_session_add(w->t,&q,&p->process)!=AIOS_OK)return;
    if(pid && aios_host_process_started(pid,&started)==AIOS_OK)(void)aios_session_set_process(w->t,p->process,pid,started);
    (void)aios_session_relate(w->t,p->process,AIOS_BOND_EXECUTES,s,&l);
}
/* Takes the engine from the page that is needed least, if all are taken. */
static void make_room(web *w,const page *but) {
    while(w->c.engines && !but->engine && engines_active(w->c.engines)>=engines_count(w->c.engines)) {
        const page *least=NULL;uint32_t relevance=0;aios_session_view v;
        for(uint32_t i=0;i<w->c.pages;i++) {
            const page *p=&w->pages[i];
            if(!p->used || !p->engine || p==but || aios_session_get(w->t,p->id,&v,sizeof(v))!=AIOS_OK || (v.flags&(AIOS_SESSION_FLAGS&~AIOS_SESSION_AUTHORIZED)))continue;
            if(!least || v.relevance<relevance){least=p;relevance=v.relevance;}
        }
        if(!least || aios_session_shrink(w->t,least->id,AIOS_RESIDENCY_COMPACTED,NULL)!=AIOS_OK)return;
    }
}
/* An engine for the page if it has none, and what is at the address. */
static int load(web *w,page *p,aios_session s,const char *address) {
    page_facts f;char *text;uint32_t bytes,at;int fresh=0;
    if(!w->c.engines){(void)snprintf(w->why,sizeof(w->why),"no browser engine is installed or allowed here");return AIOS_REFUSED;}
    if(!web_facts(w->t,s,&f))return AIOS_INTERNAL;
    if(p->engine && !engine_alive(w->c.engines,p->engine-1,NULL,NULL))end_engine(w,p);
    if(!p->engine) {
        int rc=engine_start(w->c.engines,&at,w->why);if(rc!=AIOS_OK)return rc;
        p->engine=at+1;fresh=1;show_process(w,p,s);
    }
    aios_reservation most;
    int rc=room_for_text(w,&most);
    if(rc==AIOS_OK) {
        rc=engine_load(w->c.engines,p->engine-1,address,&f,&text,&bytes,w->why);
        if(rc!=AIOS_OK)(void)aios_ledger_rollback(w->c.ledger,&most);
        else if((rc=keep_text(w,p,text,bytes,&most))!=AIOS_OK)free(text);
    }
    /* What it shows now is not known, or is half of another page: the text that is here stays, and
       it goes. Only one that has nothing new to say about the same page is as good as before. */
    if(rc!=AIOS_OK){if(fresh || address || rc!=AIOS_REFUSED)end_engine(w,p);return rc;}
    rc=keep_facts(w,s,&f);
    if(rc==AIOS_BUSY) {
        if(!p->news)p->news=malloc(sizeof(*p->news));
        if(p->news)*p->news=f;
        rc=AIOS_OK;
    }
    return rc;
}

/* --- the contract ------------------------------------------------------------------ */
int web_quiesce(web *w,aios_session s,void *user){(void)w;(void)s;(void)user;return AIOS_OK;}      /* one call at a time as it is */
int web_resume(web *w,aios_session s,void *user) {
    page *p=user;page_facts f;
    if(!w->live || p->engine)return AIOS_OK;
    return web_facts(w->t,s,&f)?load(w,p,s,f.url):AIOS_INTERNAL;
}
int web_compact(web *w,aios_session s,void *user) {
    page *p=user;
    if(p->engine && engine_alive(w->c.engines,p->engine-1,NULL,NULL))(void)load(w,p,s,NULL);       /* as it looks now, if it says */
    end_engine(w,p);
    return AIOS_OK;
}
int web_measure(web *w,aios_session s,void *user,uint64_t *resident,uint64_t *reclaimable) {
    page *p=user;uint64_t engine=0;(void)s;
    if(p->engine)(void)engine_alive(w->c.engines,p->engine-1,&engine,NULL);
    *resident=engine+p->bytes;*reclaimable=*resident;
    return AIOS_OK;
}
int web_view(web *w,aios_session s,void *user,const void **state,uint64_t *bytes) {
    page *p=user;(void)w;(void)s;
    if(!p->text || !p->bytes)return AIOS_REFUSED;
    *state=p->text;*bytes=p->bytes;return AIOS_OK;
}
int web_release(web *w,aios_session s,void *user){(void)s;end_engine(w,user);forget_text(w,user);return AIOS_OK;}
int web_restore(web *w,aios_session s,void *user,const void *state,uint64_t bytes) {
    page *p=user;aios_session_view v;page_facts f;
    if(aios_session_get(w->t,s,&v,sizeof(v))!=AIOS_OK)return AIOS_INTERNAL;
    if(v.state==AIOS_RESIDENCY_RECONSTRUCTIBLE)return page_read(state,(uint32_t)bytes,&f)?load(w,p,s,f.url):AIOS_INTERNAL;
    char *text=malloc((size_t)bytes+1);if(!text)return AIOS_NOMEM;
    memcpy(text,state,(size_t)bytes);text[bytes]=0;
    int rc=keep_text(w,p,text,(uint32_t)bytes,NULL);
    if(rc!=AIOS_OK){free(text);return rc;}
    if(w->live && web_facts(w->t,s,&f))rc=load(w,p,s,f.url);
    if(rc!=AIOS_OK)forget_text(w,p);
    return rc;
}

/* --- what the user asks for ----------------------------------------------------------- */
static page *page_of(web *w,aios_session s) {
    for(uint32_t i=0;i<w->c.pages;i++)if(w->pages[i].used && !memcmp(&w->pages[i].id,&s,sizeof(s)))return &w->pages[i];
    return NULL;
}
static void remeasure(web *w,page *p,aios_session s) {
    uint64_t r,c;(void)web_measure(w,s,p,&r,&c);(void)aios_session_set_memory(w->t,s,r,c,0);settle(w,p);
}
int web_open(web *w,const char *url,aios_session *out,char *why) {
    if(!page_url_valid(url)){(void)snprintf(why,128,"not an address that can be opened: http or https, without a name or password in it");return AIOS_INVALID;}
    page *p=NULL;
    for(uint32_t i=0;i<w->c.pages && !p;i++)if(!w->pages[i].used)p=&w->pages[i];
    aios_session_spec q;memset(&q,0,sizeof(q));aios_session_link l;
    q.size=sizeof(q);q.kind=AIOS_SESSION_WEBSITE;q.name="page";q.capabilities=AIOS_SESSION_CAPABILITIES;q.flags=AIOS_SESSION_AUTHORIZED;
    q.restore_peak_bytes=w->c.text_bytes;q.restore_cost_ns=UINT64_C(1000000000);q.user=p;
    int rc=p?aios_session_add(w->t,&q,out):AIOS_NOMEM;
    if(rc!=AIOS_OK){(void)snprintf(why,128,"no more sessions can be kept: close one first");return rc;}
    memset(p,0,sizeof(*p));p->kind=THING_PAGE;p->used=1;p->id=*out;
    page_facts f;memset(&f,0,sizeof(f));(void)snprintf(f.url,sizeof(f.url),"%s",url);
    rc=keep_facts(w,*out,&f);
    if(rc!=AIOS_OK)(void)snprintf(why,128,"no more pages can be kept: close one first");
    if(rc==AIOS_OK && !w->has_browser) {
        aios_session_spec b;memset(&b,0,sizeof(b));b.size=sizeof(b);b.kind=AIOS_SESSION_BROWSER;b.name="terminal browser";
        w->has_browser=aios_session_add(w->t,&b,&w->browser)==AIOS_OK;
    }
    if(rc==AIOS_OK) {
        if(w->has_browser)(void)aios_session_relate(w->t,w->browser,AIOS_BOND_OWNS,*out,&l);
        make_room(w,p);
        if((rc=load(w,p,*out,url))!=AIOS_OK)(void)snprintf(why,128,"%s",w->why);
    }
    if(rc!=AIOS_OK){(void)web_close(w,*out);return rc;}
    (void)aios_session_touched(w->t,*out,AIOS_TOUCH_OPEN);
    remeasure(w,p,*out);
    return AIOS_OK;
}
static int wake(web *w,aios_session s,int live,char *why) {
    page *p=page_of(w,s);aios_session_view v;
    if(p)settle(w,p);
    if(!p || aios_session_get(w->t,s,&v,sizeof(v))!=AIOS_OK){(void)snprintf(why,128,"there is no such page");return AIOS_STALE;}
    if(v.state==AIOS_RESIDENCY_RECONSTRUCTIBLE)live=1;
    if(live)make_room(w,p);
    w->live=live;w->why[0]=0;
    int rc;uint64_t until=0;
    while((rc=aios_session_wake(w->t,s))==AIOS_REFUSED && !w->why[0] && w->c.engines && engine_patient(w->c.engines,&until,w->why));
    /* Active, but with the text alone: it was only read. */
    if(rc==AIOS_OK && live && !p->engine){page_facts f;rc=web_facts(w->t,s,&f)?load(w,p,s,f.url):AIOS_INTERNAL;}
    w->live=0;
    if(rc!=AIOS_OK)(void)snprintf(why,128,"%s",rc==AIOS_BUSY?"it has only just been brought back; try again in a second":w->why[0]?w->why:"not enough free memory now");
    remeasure(w,p,s);
    return rc;
}
int web_wake(web *w,aios_session s,char *why){return wake(w,s,1,why);}
int web_go(web *w,aios_session s,const char *url,char *why) {
    if(!page_url_valid(url)){(void)snprintf(why,128,"not an address that can be opened: http or https, without a name or password in it");return AIOS_INVALID;}
    int rc=wake(w,s,1,why);if(rc!=AIOS_OK)return rc;
    page *p=page_of(w,s);
    if((rc=load(w,p,s,url))!=AIOS_OK)(void)snprintf(why,128,"%s",w->why);
    else (void)aios_session_touched(w->t,s,AIOS_TOUCH_INPUT);
    remeasure(w,p,s);
    return rc;
}
int web_text(web *w,aios_session s,uint32_t offset,const char **text,uint32_t *bytes,uint32_t *total,char *why) {
    page *p=page_of(w,s);page_facts f;int rc;
    if(!p){(void)snprintf(why,128,"there is no such page");return AIOS_STALE;}
    if(!p->text && (rc=wake(w,s,0,why))!=AIOS_OK)return rc;
    if(!offset && p->engine)(void)load(w,p,s,NULL);                           /* what its scripts have done since */
    if(!p->text){(void)snprintf(why,128,"it has no text");return AIOS_REFUSED;}
    if(offset>p->bytes)offset=p->bytes;
    while(offset && offset<p->bytes && ((unsigned char)p->text[offset]&0xc0)==0x80)offset--;
    *text=p->text+offset;*total=p->bytes;*bytes=(uint32_t)text_cut(*text,p->bytes-offset,PIECE);
    if(web_facts(w->t,s,&f) && f.position!=offset){f.position=offset;(void)keep_facts(w,s,&f);}
    (void)aios_session_touched(w->t,s,AIOS_TOUCH_INPUT);
    return AIOS_OK;
}
int web_close(web *w,aios_session s) {
    page *p=page_of(w,s);if(!p)return AIOS_STALE;
    (void)web_release(w,s,p);
    int rc=aios_session_retire(w->t,s);
    if(rc==AIOS_OK)free(p->news);
    if(rc==AIOS_OK)memset(p,0,sizeof(*p));
    return rc;
}
void web_step(web *w) {
    if(w->c.engines)engines_step(w->c.engines);
    for(uint32_t i=0;i<w->c.pages;i++) {
        page *p=&w->pages[i];const aios_session s=p->id;page_facts f;
        if(!p->used)continue;
        settle(w,p);
        if(!p->engine)continue;
        if(engine_alive(w->c.engines,p->engine-1,NULL,NULL)){remeasure(w,p,s);continue;}
        end_engine(w,p);w->lost++;
        if(web_facts(w->t,s,&f)){f.flags|=PAGE_ENGINE_LOST;(void)keep_facts(w,s,&f);}
        (void)aios_session_shrink(w->t,s,p->text?AIOS_RESIDENCY_COMPACTED:AIOS_RESIDENCY_RECONSTRUCTIBLE,NULL);
        remeasure(w,p,s);
    }
}
uint32_t web_lost(web *w){return w->lost;}
void web_destroy(web *w) {
    if(!w)return;
    for(uint32_t i=0;i<w->c.pages;i++)if(w->pages[i].used){if(w->pages[i].engine)engine_stop(w->c.engines,w->pages[i].engine-1);forget_text(w,&w->pages[i]);free(w->pages[i].news);}
    free(w->pages);free(w);
}
