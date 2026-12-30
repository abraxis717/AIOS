/* aiosctl sessions, session and web: talks to the session keeper (aios-sessions), one line
 * and its answer. */
#define _GNU_SOURCE
#include "aiosctl_sessions.h"
#include "../src/service/json.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
enum {OK=0,FAILED=1,USAGE=2,NO_INSTANCE=3};
#define MOST (JSON_MAX_BYTES+8u)
/* The answer without its last line, or NULL. */
static char *ask(const char *line,int *none) {
    struct sockaddr_un a;memset(&a,0,sizeof(a));a.sun_family=AF_UNIX;const char *d=getenv("XDG_RUNTIME_DIR");
    *none=1;
    if(!d || snprintf(a.sun_path,sizeof(a.sun_path),"%s/aios-sessions.sock",d)>=(int)sizeof(a.sun_path))return NULL;
    int fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);if(fd<0)return NULL;
    const struct timeval limit={200,0};(void)setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&limit,sizeof(limit));
    char *b=NULL;size_t n=0,size=strlen(line);ssize_t got=0;
    if(connect(fd,(struct sockaddr*)&a,sizeof(a))==0) {
        *none=0;b=malloc(MOST+1);
        if(b && send(fd,line,size,MSG_NOSIGNAL)==(ssize_t)size && send(fd,"\n",1,MSG_NOSIGNAL)==1)
            while(n<MOST && ((got=recv(fd,b+n,MOST-n,0))>0 || (got<0 && errno==EINTR)))n+=got>0?(size_t)got:0;
    }
    (void)close(fd);
    if(!b || n<3 || memcmp(b+n-3,"\n.\n",3)){free(b);return NULL;}
    b[n-3]=0;return b;
}
/* Asks, and takes an error and an absent keeper off the caller's hands. */
static json *tell(const char *line,int *rc) {
    int none;char why[100];char *b=ask(line,&none);
    *rc=OK;
    if(!b){if(none){puts("Sessions: nobody keeps them here. The desktop starts aios-sessions; without it:\n  aios-run --delegate -- aios-sessions");*rc=NO_INSTANCE;}
           else {fputs("no answer\n",stderr);*rc=FAILED;}return NULL;}
    if(!strncmp(b,"error: ",7)){fprintf(stderr,"%s\n",b+7);free(b);*rc=FAILED;return NULL;}
    if(!strcmp(b,"ok")){free(b);return NULL;}
    json *j=aios_json_parse(b,strlen(b),why,sizeof(why));
    if(!j){fprintf(stderr,"the answer makes no sense: %s\n",why);*rc=FAILED;}
    free(b);return j;
}
static double num(const json *j,const char *path){j=aios_json_path(j,path);return j && j->type==JSON_NUMBER?j->number:0;}
static const char *str(const json *j,const char *path){j=aios_json_path(j,path);return j && j->type==JSON_STRING?j->text:"";}
static int yes(const json *j,const char *path){j=aios_json_path(j,path);return j && j->type==JSON_TRUE;}
static const char *size(double b,char *out) {
    static const char *const unit[]={"B","KiB","MiB","GiB"};int i=0;
    if(b<=0)return "-";
    while(b>=1024 && i<3){b/=1024;i++;}
    (void)snprintf(out,24,i?"%.1f %s":"%.0f %s",b,unit[i]);return out;
}
static const char *age(double s,char *out) {
    if(s<0)return "never";
    if(s<120)(void)snprintf(out,24,"%.0f s",s);else if(s<7200)(void)snprintf(out,24,"%.0f min",s/60);else (void)snprintf(out,24,"%.1f h",s/3600);
    return out;
}
static void words(const json *l,char *out,size_t n) {
    size_t at=0;out[0]=0;
    for(const json *c=l?l->child:NULL;c;c=c->next)if(c->type==JSON_STRING && at<n)at+=(size_t)snprintf(out+at,n-at,"%s%s",at?",":"",c->text);
}
static void row(const json *s,int pages) {
    char a[24],b[24],c[24],why[160];words(aios_json_get(s,"protection"),why,sizeof(why));
    const double held=num(s,"resident_bytes")+num(s,"compressed_bytes");
    if(pages)printf("%6.0f  %-16s %10s  %8s  %4.0f%%  %-32.60s %s\n",num(s,"id"),str(s,"state"),size(held,a),age(num(s,"touched_s"),b),num(s,"relevance")*100,str(s,"title")[0]?str(s,"title"):str(s,"name"),str(s,"url"));
    else printf("%6.0f  %-12s %-16s %10s %10s  %8s  %4.0f%%  %-28.40s %s\n",num(s,"id"),str(s,"kind"),str(s,"state"),size(held,a),size(num(s,"reclaimable_bytes"),c),age(num(s,"touched_s"),b),num(s,"relevance")*100,str(s,"name"),why);
}
static int list(int pages) {
    unsigned from=0,n=0;int rc;
    do {
        char line[32];(void)snprintf(line,sizeof(line),"%s\t%u",pages?"pages":"list",from);
        json *j=tell(line,&rc);if(!j)return rc;
        const json *all=aios_json_get(j,"sessions");
        for(const json *s=all?all->child:NULL;s;s=s->next) {
            if(!n++)puts(pages?"    ID  STATE                MEMORY      USED   REL  TITLE":"    ID  KIND         STATE                MEMORY  CAN GIVE      USED   REL  NAME                         STAYS BECAUSE");
            row(s,pages);
        }
        from=(unsigned)num(j,"next");aios_json_free(j);
    } while(from);
    if(!n)puts(pages?"No pages are open.":"No sessions.");
    return OK;
}
static int status(void) {
    int rc;char a[24];json *j=tell("status",&rc);if(!j)return rc;
    printf("Sessions                   %.0f of %.0f, %.0f resident, %.0f dormant\n",num(j,"sessions"),num(j,"capacity"),num(j,"resident"),num(j,"dormant"));
    printf("Their memory               %s\n",size(num(j,"resident_bytes"),a));printf("Compressed state           %s",size(num(j,"store_bytes"),a));printf(" of %s\n",size(num(j,"policy.store_bytes"),a));
    printf("Usable memory              %s\n",size(num(j,"policy.usable_bytes"),a));printf("Never given to anybody     %s\n",size(num(j,"policy.emergency_bytes"),a));
    printf("Browser engines            %s\n",!str(j,"engine.program")[0]?"none can be started here":yes(j,"engine.contained")?"contained by a control group":"not contained");
    printf("At once, at most           %.0f, each",num(j,"policy.engines"));printf(" %s\n",size(num(j,"policy.engine_bytes"),a));
    printf("State is kept in           %s: %s\n",str(j,"storage.kind"),yes(j,"storage.volatile")?"memory only, gone at the end":yes(j,"storage.in_memory")?"memory, but it may be swapped to a disk":"not known to be memory");
    printf("Temporary files            %s: %s\n",str(j,"temporary.kind"),yes(j,"temporary.volatile")?"memory only":"may reach a disk");
    printf("Home, with browser profile %s: %s\n",str(j,"home.kind"),yes(j,"home.volatile")?"memory only":"may reach a disk");
    if(num(j,"disk_swaps")>0)printf("Swap                       %.0f on a disk: the rule \"no swap on disks\" is not kept\n",num(j,"disk_swaps"));
    puts("Breakers");
    const json *b=aios_json_get(j,"breakers");
    for(const json *c=b?b->child:NULL;c;c=c->next)printf("  %-24s %s\n",c->key,c->type==JSON_STRING?c->text:"?");
    aios_json_free(j);return OK;
}
static int number(const char *s){size_t n=strlen(s);return n && n<20 && strspn(s,"0123456789")==n;}
/* An action on one, and what became of it. */
static int act(const char *what,const char *id,int pages) {
    char line[64];int rc;
    if(!number(id))return USAGE;
    (void)snprintf(line,sizeof(line),"%s\t%s",what,id);
    json *j=tell(line,&rc);
    if(j){row(j,pages);aios_json_free(j);}else if(rc==OK)puts("done");
    return rc;
}
static int member(const char *word,const char *const *of){for(;*of;of++)if(!strcmp(word,*of))return 1;return 0;}
int ctl_sessions(int n,char **a){return n==0?list(0):n==1 && !strcmp(a[0],"status")?status():USAGE;}
int ctl_session(int n,char **a) {
    static const char *const can[]={"pin","unpin","compact","dormant","restore","close",NULL};
    return n==2 && member(a[0],can)?act(a[0],a[1],0):USAGE;
}
int ctl_web(int n,char **a) {
    static const char *const can[]={"focus","pin","unpin","compact","dormant","restore","close",NULL};
    char line[4096];int rc;json *j;
    if(n==1 && !strcmp(a[0],"list"))return list(1);
    if(n==2 && member(a[0],can))return act(a[0],a[1],1);
    if((n==2 && !strcmp(a[0],"open")) || (n==3 && !strcmp(a[0],"go") && number(a[1]))) {
        if(strpbrk(a[n-1],"\t\r\n") || snprintf(line,sizeof(line),n==2?"open\t%s":"go\t%s\t%s",a[1],n==3?a[2]:"")>=(int)sizeof(line)){fputs("not an address\n",stderr);return FAILED;}
        if(!(j=tell(line,&rc)))return rc;
        row(j,1);aios_json_free(j);return OK;
    }
    if((n==2 || n==3) && !strcmp(a[0],"read") && number(a[1]) && (n==2 || number(a[2]))) {
        /* From there to the end, piece by piece. */
        unsigned long from=n==3?strtoul(a[2],NULL,10):0;int more=1;
        while(more) {
            (void)snprintf(line,sizeof(line),"read\t%s\t%lu",a[1],from);
            if(!(j=tell(line,&rc)))return rc;
            const char *t=str(j,"text");
            if(n==2 && !from && str(j,"title")[0])printf("%s\n%s\n\n",str(j,"title"),str(j,"url"));
            fputs(t,stdout);from+=strlen(t);more=yes(j,"more") && *t;aios_json_free(j);
        }
        return OK;
    }
    return USAGE;
}
