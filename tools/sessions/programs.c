#define _GNU_SOURCE
#include "programs.h"
#include "text.h"
#include "web.h"
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define PROCESSES 4096u
#define TREE 256u
#define MS UINT64_C(1000000)
#define RELEASE_MS 3000
#define RESTORE_MS 15000
typedef struct {int used;aios_session id;char name[AIOS_SESSION_NAME+1];uint32_t instances;} application;
typedef struct {
    int kind,used;                     /* kind first, as in every thing of the graph */
    aios_session id,process;
    uint32_t application,windows,window;   /* window: the latest of them */
    int64_t pid;uint64_t started;
    int away;                          /* put away, or being so: it stays without a process */
    int leaving;                       /* being put away: until it is over, its window and process are the old ones */
    int restoring;                     /* a process is being waited for */
    int browser;
} instance;
typedef struct {int used;uint32_t window;aios_session id;uint32_t instance;} pane;
struct programs {
    aios_sessions *t;programs_tell tell;void *user;
    pthread_mutex_t lock;
    application apps[PROGRAMS_APPLICATIONS];
    instance all[PROGRAMS_INSTANCES];
    pane panes[PROGRAMS_WINDOWS];
    uint32_t next;                     /* to be measured */
};
#define LOCK(p) (void)pthread_mutex_lock(&(p)->lock)
#define UNLOCK(p) (void)pthread_mutex_unlock(&(p)->lock)
static void rest(uint64_t ns){struct timespec t={(time_t)(ns/1000000000),(long)(ns%1000000000)};nanosleep(&t,NULL);}
programs *programs_make(aios_sessions *t,programs_tell tell,void *user) {
    programs *p=calloc(1,sizeof(*p));if(!p)return NULL;
    p->t=t;p->tell=tell;p->user=user;
    if(pthread_mutex_init(&p->lock,NULL)){free(p);return NULL;}
    return p;
}
void programs_destroy(programs *p){if(p){(void)pthread_mutex_destroy(&p->lock);free(p);}}

/* --- processes ----------------------------------------------------------------------- */
typedef struct {int32_t pid,parent,group,session,front;} process;   /* front: the group its terminal listens to; -1: no terminal */
static uint32_t everybody(process *out,uint32_t most) {
    DIR *d=opendir("/proc");uint32_t n=0;
    if(!d)return 0;
    for(struct dirent *e;n<most && (e=readdir(d));) {
        char path[300],b[512];if(e->d_name[0]<'1' || e->d_name[0]>'9')continue;
        (void)snprintf(path,sizeof(path),"/proc/%s/stat",e->d_name);
        FILE *f=fopen(path,"re");if(!f)continue;
        size_t got=fread(b,1,sizeof(b)-1,f);(void)fclose(f);b[got]=0;
        const char *end=strrchr(b,')');process *q=&out[n];char state;
        if(end && sscanf(end+1," %c %d %d %d %*d %d",&state,&q->parent,&q->group,&q->session,&q->front)==5 && state!='Z'){q->pid=atoi(e->d_name);n++;}
    }
    closedir(d);return n;
}
int programs_tree(int64_t pid,uint64_t *bytes,uint32_t *processes,int *busy) {
    *bytes=0;*processes=0;*busy=0;
    process *all=calloc(PROCESSES,sizeof(*all));if(!all)return AIOS_NOMEM;
    uint32_t n=everybody(all,PROCESSES),in[TREE],count=0;
    for(uint32_t i=0;i<n;i++)if(all[i].pid==pid)in[count++]=i;
    for(uint32_t at=0;at<count;at++) {
        const process *q=&all[in[at]];uint64_t share,own;
        for(uint32_t i=0;i<n && count<TREE;i++)if(all[i].parent==q->pid && all[i].pid!=pid)in[count++]=i;
        if(aios_host_process_memory(q->pid,&share,&own)==AIOS_OK)*bytes+=share;
        /* A shell leads the session of its terminal. When another group is in front, a command runs. */
        if(at && q->front>0 && q->group==q->front && q->session!=q->front)*busy=1;
    }
    *processes=count;free(all);
    return count?AIOS_OK:AIOS_STALE;
}

/* --- what the desktop reports ------------------------------------------------------------ */
static int add(programs *p,uint32_t kind,const char *name,uint32_t can,void *user,aios_session *out) {
    aios_session_spec s;memset(&s,0,sizeof(s));
    s.size=sizeof(s);s.kind=kind;s.name=name;s.capabilities=can;s.user=user;s.restore_cost_ns=1000*MS;
    return aios_session_add(p->t,&s,out);
}
static void name_of(char *out,const char *from){size_t n=text_cut(from,strlen(from),AIOS_SESSION_NAME);memcpy(out,from,n);out[n]=0;text_clean(out,n,0);}
static application *application_of(programs *p,const char *name) {
    application *free_=NULL;
    for(uint32_t i=0;i<PROGRAMS_APPLICATIONS;i++) {
        application *a=&p->apps[i];
        if(a->used && !strcmp(a->name,name))return a;
        if(!a->used && !free_)free_=a;
    }
    if(!free_ || add(p,AIOS_SESSION_APPLICATION,name,0,NULL,&free_->id)!=AIOS_OK)return NULL;
    free_->used=1;free_->instances=0;(void)snprintf(free_->name,sizeof(free_->name),"%s",name);
    return free_;
}
static void has_process(programs *p,instance *i,int64_t pid,uint64_t started) {
    aios_session_link l;
    i->pid=pid;i->started=started;
    if(add(p,AIOS_SESSION_PROCESS,"process",0,NULL,&i->process)!=AIOS_OK)return;
    (void)aios_session_set_process(p->t,i->process,pid,started);
    (void)aios_session_relate(p->t,i->process,AIOS_BOND_EXECUTES,i->id,&l);
}
static void lost_process(programs *p,instance *i){(void)aios_session_retire(p->t,i->process);i->pid=0;i->started=0;}
static instance *instance_of(programs *p,application *a,const programs_window *w,uint64_t started) {
    static const char *const browsers[]={"firefox","navigator","chromium","google-chrome"};
    const uint32_t at=(uint32_t)(a-p->apps);instance *free_=NULL;aios_session_link l;
    for(uint32_t k=0;k<PROGRAMS_INSTANCES;k++) {
        instance *i=&p->all[k];
        if(!i->used){if(!free_)free_=i;continue;}
        if(i->application!=at)continue;
        if(i->pid==w->pid && i->started==started)return i;
        if(i->away && !i->pid){has_process(p,i,w->pid,started);return i;}      /* it has come back */
    }
    if(!free_)return NULL;
    int browser=0;for(size_t k=0;k<sizeof(browsers)/sizeof(*browsers);k++)browser|=!strcasecmp(browsers[k],w->class_name);
    const uint32_t can=w->restorable && w->entry[0] && started?AIOS_SESSION_CAN_QUIESCE|AIOS_SESSION_CAN_RECONSTRUCT:0;
    memset(free_,0,sizeof(*free_));free_->kind=THING_PROGRAM;
    if(add(p,browser?AIOS_SESSION_BROWSER:AIOS_SESSION_INSTANCE,a->name,can,free_,&free_->id)!=AIOS_OK)return NULL;
    free_->used=1;free_->application=at;free_->browser=browser;a->instances++;
    (void)aios_session_relate(p->t,a->id,AIOS_BOND_OWNS,free_->id,&l);
    if(can)(void)aios_session_describe(p->t,free_->id,w->entry,(uint32_t)strlen(w->entry));
    if(started)has_process(p,free_,w->pid,started);
    return free_;
}
static pane *pane_of(programs *p,uint32_t window) {
    for(uint32_t i=0;i<PROGRAMS_WINDOWS;i++)if(p->panes[i].used && p->panes[i].window==window)return &p->panes[i];
    return NULL;
}
static void forget_if_over(programs *p,instance *i) {
    uint64_t now;
    if(i->windows || i->away)return;
    if(i->pid && aios_host_process_started(i->pid,&now)==AIOS_OK && now==i->started)return;    /* it goes on without a window */
    if(i->pid)lost_process(p,i);
    if(aios_session_retire(p->t,i->id)!=AIOS_OK)return;      /* again with the next look */
    application *a=&p->apps[i->application];
    i->used=0;
    if(!--a->instances && aios_session_retire(p->t,a->id)==AIOS_OK)a->used=0;
}
int programs_seen(programs *p,const programs_window *w) {
    char name[AIOS_SESSION_NAME+1],title[AIOS_SESSION_NAME+1];int rc=AIOS_OK;aios_session_link l;
    if(!w->window || !w->class_name[0])return AIOS_INVALID;
    name_of(name,w->class_name);name_of(title,w->title[0]?w->title:w->class_name);
    LOCK(p);
    pane *q=pane_of(p,w->window);
    if(q){(void)aios_session_rename(p->t,q->id,title);UNLOCK(p);return AIOS_OK;}
    uint64_t started=0;
    if(w->pid>0 && aios_host_process_started(w->pid,&started)!=AIOS_OK)started=0;
    for(uint32_t i=0;i<PROGRAMS_WINDOWS && !q;i++)if(!p->panes[i].used)q=&p->panes[i];
    application *a=q?application_of(p,name):NULL;
    instance *i=a?instance_of(p,a,w,started):NULL;
    if(!i || add(p,AIOS_SESSION_WINDOW,title,0,NULL,&q->id)!=AIOS_OK)rc=AIOS_NOMEM;
    else {
        q->used=1;q->window=w->window;q->instance=(uint32_t)(i-p->all);i->windows++;i->window=w->window;
        (void)aios_session_relate(p->t,i->id,AIOS_BOND_OWNS,q->id,&l);
    }
    if(rc!=AIOS_OK && i)forget_if_over(p,i);
    else if(rc!=AIOS_OK && a && !a->instances && aios_session_retire(p->t,a->id)==AIOS_OK)a->used=0;
    UNLOCK(p);return rc;
}
int programs_gone(programs *p,uint32_t window) {
    LOCK(p);
    pane *q=pane_of(p,window);
    if(q) {
        instance *i=&p->all[q->instance];
        (void)aios_session_retire(p->t,q->id);q->used=0;i->windows--;
        if(i->window==window){i->window=0;for(uint32_t k=0;k<PROGRAMS_WINDOWS;k++)if(p->panes[k].used && p->panes[k].instance==q->instance)i->window=p->panes[k].window;}
        forget_if_over(p,i);
    }
    UNLOCK(p);return q?AIOS_OK:AIOS_STALE;
}
int programs_returned(programs *p,aios_session *s) {
    int found=0;
    LOCK(p);
    for(uint32_t k=0;k<PROGRAMS_INSTANCES && !found;k++) {
        const instance *i=&p->all[k];
        if(i->used && i->away && i->pid && i->windows && !i->leaving && !i->restoring){*s=i->id;found=1;}
    }
    UNLOCK(p);return found;
}
int programs_close(programs *p,aios_session s) {
    char line[40]="";int rc=AIOS_STALE;
    const uint32_t window=programs_window_of(p,s);
    if(window){(void)snprintf(line,sizeof(line),"close %u",window);return p->tell && p->tell(p->user,line)?AIOS_OK:AIOS_REFUSED;}
    LOCK(p);
    for(uint32_t k=0;k<PROGRAMS_INSTANCES;k++) {
        instance *i=&p->all[k];
        if(!i->used || memcmp(&i->id,&s,sizeof(s)))continue;
        i->away=0;forget_if_over(p,i);rc=i->used?AIOS_BUSY:AIOS_OK;
        break;
    }
    UNLOCK(p);return rc;
}
int programs_focus(programs *p,uint32_t window) {
    LOCK(p);
    pane *q=pane_of(p,window);
    (void)aios_session_focus(p->t,q?p->all[q->instance].id:(aios_session){0,0,0});
    if(q)(void)aios_session_touched(p->t,q->id,AIOS_TOUCH_ACTIVATE);
    UNLOCK(p);return q || !window?AIOS_OK:AIOS_STALE;
}
int programs_input(programs *p,uint32_t window) {
    LOCK(p);
    pane *q=pane_of(p,window);
    if(q)(void)aios_session_touched(p->t,q->id,AIOS_TOUCH_INPUT);
    UNLOCK(p);return q?AIOS_OK:AIOS_STALE;
}
void programs_step(programs *p) {
    LOCK(p);
    instance *i=NULL;int64_t pid=0;aios_session id={0,0,0};
    for(uint32_t k=0;k<PROGRAMS_INSTANCES && !pid;k++) {
        i=&p->all[p->next++%PROGRAMS_INSTANCES];
        if(!i->used)continue;
        forget_if_over(p,i);
        if(i->used && i->pid){pid=i->pid;id=i->id;}
    }
    UNLOCK(p);
    uint64_t bytes;uint32_t n;int busy;
    if(!pid || programs_tree(pid,&bytes,&n,&busy)!=AIOS_OK)return;
    (void)aios_session_set_memory(p->t,id,bytes,0,0);
    (void)aios_session_set_flags(p->t,id,busy?AIOS_SESSION_BUSY:0,busy?0:AIOS_SESSION_BUSY);
}
uint32_t programs_window_of(programs *p,aios_session s) {
    uint32_t w=0;
    LOCK(p);
    for(uint32_t k=0;k<PROGRAMS_WINDOWS && !w;k++)if(p->panes[k].used && !memcmp(&p->panes[k].id,&s,sizeof(s)))w=p->panes[k].window;
    for(uint32_t k=0;k<PROGRAMS_INSTANCES && !w;k++)if(p->all[k].used && !memcmp(&p->all[k].id,&s,sizeof(s)))w=p->all[k].window;
    UNLOCK(p);return w;
}

/* --- the contract --------------------------------------------------------------------------- */
int programs_quiesce(programs *p,aios_session s,void *user) {
    instance *i=user;(void)s;uint64_t bytes;uint32_t n;int busy=0;
    LOCK(p);const int one=i->windows==1 && i->pid;const int64_t pid=i->pid;UNLOCK(p);
    return one && programs_tree(pid,&bytes,&n,&busy)==AIOS_OK && !busy?AIOS_OK:AIOS_BUSY;
}
int programs_resume(programs *p,aios_session s,void *user){(void)p;(void)s;(void)user;return AIOS_OK;}
int programs_measure(programs *p,aios_session s,void *user,uint64_t *resident,uint64_t *reclaimable) {
    instance *i=user;uint32_t n;int busy;(void)s;
    LOCK(p);const int64_t pid=i->pid;UNLOCK(p);
    *resident=0;
    if(pid)(void)programs_tree(pid,resident,&n,&busy);
    *reclaimable=*resident;return AIOS_OK;
}
/* Asked, as by its own button, and then watched. Only when that process is over is it gone. */
int programs_release(programs *p,aios_session s,void *user) {
    instance *i=user;char line[40];(void)s;uint64_t now;
    LOCK(p);
    const int64_t pid=i->pid;const uint64_t started=i->started;
    (void)snprintf(line,sizeof(line),"close %u",i->window);i->away=i->leaving=1;
    UNLOCK(p);
    int over=0;
    if(p->tell && p->tell(p->user,line))
        for(int ms=0;ms<RELEASE_MS && !over;ms+=20){over=aios_host_process_started(pid,&now)!=AIOS_OK || now!=started;if(!over)rest(20*MS);}
    LOCK(p);
    if(over && i->pid==pid)lost_process(p,i);
    if(over)i->restoring=0;
    if(!over)i->away=0;
    i->leaving=0;
    UNLOCK(p);
    return over?AIOS_OK:AIOS_BUSY;
}
int programs_restore(programs *p,aios_session s,void *user,const void *entry,uint64_t bytes) {
    instance *i=user;char line[300];int back=0;(void)s;
    if(bytes>250 || !p->tell)return AIOS_REFUSED;
    (void)snprintf(line,sizeof(line),"launch %.*s",(int)bytes,(const char*)entry);
    LOCK(p);i->restoring=1;back=i->pid!=0;UNLOCK(p);              /* the user may have been quicker */
    if(back || p->tell(p->user,line))
        for(int ms=0;ms<RESTORE_MS && !back;ms+=20){LOCK(p);back=i->pid!=0;UNLOCK(p);if(!back)rest(20*MS);}
    LOCK(p);i->restoring=0;if(back)i->away=0;UNLOCK(p);
    return back?AIOS_OK:AIOS_REFUSED;
}
