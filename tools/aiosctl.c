/* aiosctl: diagnostics for the AIOS runtime.
 *
 * It keeps four things apart: the host, runtime instances in other processes (which
 * it can only see if they serve diagnostics), local services, and itself. */
#define _GNU_SOURCE
#include "aios/instance.h"
#include "aios/service.h"
#include "aios/version.h"
#include "aiosctl_inventory.h"
#include "aiosctl_sessions.h"
#include "../src/service/json.h"
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifndef AIOS_DATADIR
#define AIOS_DATADIR "/usr/share/aios"
#endif
#ifndef AIOS_SYSCONFDIR
#define AIOS_SYSCONFDIR "/etc/aios"
#endif
#define MS UINT64_C(1000000)
enum {OK=0,FAILED=1,USAGE=2,NO_INSTANCE=3};

static int usage(FILE *f) {
    fputs("usage: aiosctl COMMAND [options]\n\n"
          "About this host and this installation\n"
          "  version                      tool, library and ABI\n"
          "  processors                   cores, kinds of core, memory nodes, as the system reports them\n"
          "  inventory [--summary | --json | --stable] [--root DIR]\n"
          "                               what the machine is made of, how it is connected, and what of it\n"
          "                               can be given work; --json is the format for programs, --stable\n"
          "                               the same without what changes by itself, DIR a recorded machine\n"
          "  reconcile [--plan FILE] [--root DIR] [--read-only]\n"
          "                               whether this is the machine that the image was made for; changes nothing\n"
          "  doctor                       check that the runtime can work here\n"
          "  resources [NAME]             host, limits of this session, and an instance's share\n"
          "Runtime instances of your own processes, if they serve diagnostics\n"
          "  status [NAME]                which there are, and what they may do\n"
          "  contexts | lanes | memory [NAME]\n"
          "  devices [NAME]               what they have registered, how much may be used of it, how old that is\n"
          "  workloads [NAME]             programs that they supervise: state, memory, what became of them\n"
          "  snapshot [NAME]              everything, as JSON\n"
          "Local services, offered by your own processes to one another\n"
          "  services                     which there are, and how they are\n"
          "  service NAME                 connects, and says what it is, what it allows, how it is\n"
          "  call NAME OPERATION [TEXT]   one call; OPERATION is a number; the answer goes to the output\n"
          "Applications, windows and web pages, if aios-sessions keeps track of them\n"
          "  sessions [status]            which there are, what is in memory, why it stays\n"
          "  session pin | unpin | compact | dormant | restore | close ID\n"
          "  web open URL                 a page as text, in a browser engine that AIOS bounds\n"
          "  web list | read ID [OFFSET] | go ID URL\n"
          "  web focus | pin | unpin | compact | dormant | restore | close ID\n"
          "                               compact: text only, no engine; dormant: address and title only\n"
          "Profiles\n"
          "  config list\n"
          "  config show [PROFILE]        effective values\n"
          "  config validate FILE...\n"
          "Trying it out\n"
          "  demo [--profile P] [--seconds N]   an instance inside aiosctl itself,\n"
          "                               with made-up work, visible to the commands above,\n"
          "                               and the service \"demo\", whose operation 1 is an echo\n\n"
          "NAME of an instance is its name, or name.pid if several share it; NAME of a service is\n"
          "its name or the path of its socket. PROFILE is a name or a file.\n"
          "Exit status: 0 good, 1 failed, 2 wrong usage, 3 no such instance or service.\n",f);
    return f==stdout?OK:USAGE;
}
static void size_text(double b,char *out,size_t n) {
    static const char *const unit[]={"B","KiB","MiB","GiB","TiB"};int i=0;
    while(b>=1024 && i<4){b/=1024;i++;}
    (void)snprintf(out,n,i?"%.1f %s":"%.0f %s",b,unit[i]);
}
static void show_size(const char *label,double b){char t[32];size_text(b,t,sizeof(t));printf("  %-26s %s\n",label,t);}
static uint64_t now_ns(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec;}
static void rest(uint64_t ns){struct timespec t={(time_t)(ns/1000000000),(long)(ns%1000000000)};nanosleep(&t,NULL);}

/* --- instances --------------------------------------------------------------- */
typedef struct {char id[80];json *state;} instance;
static int socket_directory(char *out,size_t n) {
    const char *d=getenv("AIOS_DIAGNOSTICS_DIR"),*r=getenv("XDG_RUNTIME_DIR");
    if(d && *d=='/')return snprintf(out,n,"%s",d)<(int)n;
    return r && *r=='/' && snprintf(out,n,"%s/aios",r)<(int)n;
}
static json *ask(const char *path) {
    struct sockaddr_un a;memset(&a,0,sizeof(a));a.sun_family=AF_UNIX;
    if(strlen(path)>=sizeof(a.sun_path))return NULL;
    strcpy(a.sun_path,path);
    int fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);if(fd<0)return NULL;
    struct timeval limit={2,0};
    (void)setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&limit,sizeof(limit));
    char b[AIOS_DIAGNOSTICS_MAX+1];size_t n=0;ssize_t got=-1;
    if(connect(fd,(struct sockaddr*)&a,sizeof(a))==0)
        while((got=recv(fd,b+n,sizeof(b)-n,0))>0)n+=(size_t)got;
    (void)close(fd);
    return got==0 && n?aios_json_parse(b,n,NULL,0):NULL;
}
static int by_id(const void *a,const void *b){return strcmp(((const instance*)a)->id,((const instance*)b)->id);}
/* All that answer, up to max. */
static size_t find(const char *name,instance *out,size_t max) {
    char directory[256],path[600];size_t n=0;
    if(!socket_directory(directory,sizeof(directory)))return 0;
    DIR *d=opendir(directory);if(!d)return 0;
    for(struct dirent *e;n<max && (e=readdir(d));) {
        size_t length=strlen(e->d_name);
        if(length<6 || length-5>=sizeof(out->id) || strcmp(e->d_name+length-5,".sock"))continue;
        memcpy(out[n].id,e->d_name,length-5);out[n].id[length-5]=0;
        const char *dot=strrchr(out[n].id,'.');
        if(name && strcmp(name,out[n].id) && (!dot || strlen(name)!=(size_t)(dot-out[n].id) ||
           strncmp(name,out[n].id,strlen(name))))continue;
        (void)snprintf(path,sizeof(path),"%s/%s",directory,e->d_name);
        if((out[n].state=ask(path)))n++;            /* silent ones are remains of dead processes */
    }
    closedir(d);qsort(out,n,sizeof(*out),by_id);
    return n;
}
static double num(const json *j,const char *path){j=aios_json_path(j,path);return j && j->type==JSON_NUMBER?j->number:0;}
static const char *str(const json *j,const char *path){j=aios_json_path(j,path);return j && j->type==JSON_STRING?j->text:"-";}
static int has(const json *j,const char *path){j=aios_json_path(j,path);return j && j->type!=JSON_NULL;}
static int nobody(const char *name) {
    if(name)printf("Runtime: no instance \"%s\" answers.\n",name);
    else puts("Runtime: no instance is attached. Instances belong to applications; only those that\n"
              "serve diagnostics can be seen. \"aiosctl demo\" starts one to look at.");
    return NO_INSTANCE;
}
static void brief(const instance *i) {
    const json *s=i->state;
    printf("%s  (process %.0f, up %.0f s, library %s)\n",i->id,num(s,"pid"),num(s,"uptime_ms")/1000,str(s,"version"));
    printf("  %-26s %s, host pressure %s\n","Entitlement",
           num(s,"entitlement.permitted")?"may run":num(s,"entitlement.draining")?"stopped":"may admit, nothing to run",
           str(s,"entitlement.pressure"));
    printf("  %-26s %s\n","Decision",str(s,"entitlement.reason"));
}
static void lanes(const json *s) {
    printf("  %-26s %.0f permitted, %.0f running, %.0f exist, peak %.0f\n","Lanes",num(s,"entitlement.lanes"),
           num(s,"lanes.executing"),num(s,"lanes.capacity"),num(s,"lanes.peak"));
    printf("  %-26s %.0f granted, %.0f retired, %.0f operations\n","Tickets",num(s,"lanes.granted"),num(s,"lanes.retired"),num(s,"lanes.operations"));
    if(has(s,"pool")) {
        printf("  %-26s %.0f, of these parked %.0f\n","Workers",num(s,"pool.workers"),num(s,"pool.parked"));
        printf("  %-26s %.0f ready, %.0f deferred, %.0f held back\n","Tasks",num(s,"pool.ready"),num(s,"pool.deferred"),num(s,"pool.held"));
        printf("  %-26s %.0f completed, %.0f failed, %.0f cancelled\n","",num(s,"pool.completed"),num(s,"pool.failed"),num(s,"pool.cancelled"));
    }
}
static void contexts(const json *s) {
    if(!has(s,"contexts")){puts("  no registry");return;}
    printf("  %-26s %.0f resident, room for %.0f\n","Contexts",num(s,"contexts.resident"),num(s,"entitlement.contexts"));
    printf("  %-26s %.0f admitted, %.0f retired, %.0f refused\n","",num(s,"contexts.admitted"),num(s,"contexts.retired"),num(s,"contexts.refused"));
    if(has(s,"messages"))
        printf("  %-26s %.0f queued, %.0f delivered, %.0f ports\n","Messages",num(s,"messages.queued"),num(s,"messages.delivered"),num(s,"messages.ports"));
}
static void memory(const json *s) {
    if(has(s,"arena")) {
        show_size("Arena",num(s,"arena.capacity_bytes"));show_size("  in use",num(s,"arena.allocated_bytes"));
        show_size("  peak",num(s,"arena.peak_allocated_bytes"));
        printf("  %-26s %.1f %% internal, %.1f %% external\n","  fragmentation",num(s,"arena.internal_permille")/10,num(s,"arena.external_permille")/10);
    }
    if(has(s,"accounts")) {
        static const char *const c[]={"shared","private","scratch","metadata","communication","total"};
        printf("  %-26s %12s %12s %12s\n","Account","reserved","in use","peak");
        for(int i=0;i<6;i++) {
            char p[64],a[3][32];
            static const char *const what[]={"reserved","committed","peak_committed"};
            for(int k=0;k<3;k++){(void)snprintf(p,sizeof(p),"accounts.%s.%s",c[i],what[k]);size_text(num(s,p),a[k],sizeof(a[k]));}
            printf("    %-24s %12s %12s %12s\n",c[i],a[0],a[1],a[2]);
        }
        show_size("Budget from the FMS",num(s,"accounts.budget_bytes"));
    }
    if(has(s,"resources")) {
        char t[32];size_text(num(s,"resources.bytes"),t,sizeof(t));
        printf("  %-26s %.0f (%s), %.0f references\n","Shared resources",num(s,"resources.count"),t,num(s,"resources.references"));
    }
    puts("  These limits hold for memory obtained from the runtime, not for the whole process.");
}
/* What a device does not say is absent from the snapshot, and unknown here. */
static void bytes_of(const json *o,const char *label,const char *key) {
    if(has(o,key))show_size(label,num(o,key));else printf("  %-26s unknown\n",label);
}
static void devices(const json *s) {
    if(!has(s,"devices")){puts("  no devices used");return;}
    printf("  %-26s %.0f with the processor; %.0f operations under way, %.0f done, %.0f failed, %.0f lost\n","Devices",num(s,"devices.count"),
           num(s,"devices.outstanding"),num(s,"devices.completed"),num(s,"devices.failed"),num(s,"devices.lost"));
    const json *list=aios_json_path(s,"devices.list");
    for(const json *d=list?list->child:NULL;d;d=d->next) {
        if(!strcmp(str(d,"class"),"cpu"))continue;
        printf("  %s\n",str(d,"name"));
        printf("  %-26s %s, through %s\n","  Kind",strcmp(str(d,"class"),"simulated")?str(d,"class"):"simulated, no hardware",str(d,"backend"));
        printf("  %-26s %s, %s, pressure %s\n","  State",str(d,"state"),str(d,"reason"),str(d,"pressure"));
        if(has(d,"sample_age_ms"))printf("  %-26s %.1f s ago\n","  Measured",num(d,"sample_age_ms")/1000);
        else printf("  %-26s never\n","  Measured");
        if(num(d,"live"))printf("  %-26s %.0f operations at a time\n","  Entitlement",num(d,"permitted")?num(d,"operations"):0);
        else printf("  %-26s none in force\n","  Entitlement");
        printf("  %-26s %.0f, waiting %.0f\n","  Under way",num(d,"outstanding"),num(d,"waiting"));
        printf("  %-26s %s\n","  Unified memory",!has(d,"unified")?"unknown":num(d,"unified")?"yes":"no");
        const json *domains=aios_json_path(d,"domains");
        for(const json *m=domains?domains->child:NULL;m;m=m->next) {
            printf("  %-26s %s\n","  Memory",str(m,"kind"));
            bytes_of(m,"    physical","total_bytes");bytes_of(m,"    estimated available","available_bytes");
            bytes_of(m,"    granted","budget_bytes");bytes_of(m,"    allocated","allocated_bytes");
            bytes_of(m,"    registered","registered_bytes");
        }
    }
}
static void workloads(const json *s) {
    if(!has(s,"workloads")){puts("  no programs supervised");return;}
    printf("  %-26s %.0f of %.0f places; %.0f started, %.0f ended, %.0f failed\n","Workloads",num(s,"workloads.count"),num(s,"workloads.capacity"),
           num(s,"workloads.starts"),num(s,"workloads.ended"),num(s,"workloads.failed"));
    show_size("Reserved for them",num(s,"workloads.reserved_bytes"));show_size("Supervision itself",num(s,"workloads.overhead_bytes"));
    const json *list=aios_json_path(s,"workloads.list");
    for(const json *w=list?list->child:NULL;w;w=w->next) {
        printf("  %s (%.0f.%.0f)\n",str(w,"name"),num(w,"slot"),num(w,"generation"));
        printf("  %-26s %s%s%s, for %.1f s","  State",str(w,"state"),num(w,"frozen")?", frozen":"",num(w,"overdue")?", overdue":"",num(w,"in_state_ms")/1000);
        if(has(w,"pid"))printf(", process %.0f",num(w,"pid"));
        putchar('\n');
        if(strcmp(str(w,"cause"),"none")) {
            printf("  %-26s %s","  Over because",str(w,"cause"));
            if(has(w,"code"))printf(" (%.0f)",num(w,"code"));
            putchar('\n');
        }
        printf("  %-26s admission %s, requests %s\n","  Entitlement now",num(w,"may_admit")?"yes":"no",num(w,"may_dispatch")?"yes":"no");
        show_size("  Reserved",num(w,"reserved_bytes"));
        if(num(w,"reclaimed_bytes"))show_size("  Given back",num(w,"reclaimed_bytes"));
        if(has(w,"ceiling_bytes"))show_size("  Limit enforced",num(w,"ceiling_bytes"));else printf("  %-26s none\n","  Limit enforced");
        bytes_of(w,"  In use","current_bytes");bytes_of(w,"  Most in use","peak_bytes");
        if(has(w,"declared_bytes"))show_size("  Says of itself",num(w,"declared_bytes"));
        printf("  %-26s","  Links");
        const json *links=aios_json_path(w,"links");
        for(const json *l=links?links->child:NULL;l;l=l->next)printf(" %s%s",l->text,l->next?",":"");
        printf("%s; %.0f sent, %.0f received, %.0f without an answer\n",links && links->child?"":" none",num(w,"sent"),num(w,"received"),num(w,"outstanding"));
        printf("  %-26s %.0f bytes, %.0f of them no longer kept\n","  Messages written",num(w,"output_bytes"),num(w,"dropped_bytes"));
    }
}
static int inspect(const char *what,const char *name) {
    instance found[64];size_t n=find(name,found,64);
    if(!n)return nobody(name);
    for(size_t i=0;i<n;i++) {
        const json *s=found[i].state;
        if(i)putchar('\n');
        brief(&found[i]);
        if(!strcmp(what,"status")){contexts(s);lanes(s);}
        else if(!strcmp(what,"contexts"))contexts(s);
        else if(!strcmp(what,"lanes"))lanes(s);
        else if(!strcmp(what,"devices"))devices(s);
        else if(!strcmp(what,"workloads"))workloads(s);
        else memory(s);
        aios_json_free(found[i].state);
    }
    return OK;
}
static int snapshot(const char *name) {
    char directory[256],path[600];instance f[2];size_t n=find(name,f,2);
    for(size_t i=0;i<n;i++)aios_json_free(f[i].state);
    if(!n){fputs("no such instance\n",stderr);return NO_INSTANCE;}
    if(n>1){fputs("several instances; name one of those that \"aiosctl status\" lists\n",stderr);return USAGE;}
    (void)socket_directory(directory,sizeof(directory));
    (void)snprintf(path,sizeof(path),"%s/%s.sock",directory,f[0].id);
    struct sockaddr_un a;memset(&a,0,sizeof(a));a.sun_family=AF_UNIX;
    (void)snprintf(a.sun_path,sizeof(a.sun_path),"%.*s",(int)sizeof(a.sun_path)-1,path);
    int fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);char b[4096];ssize_t got=0;
    if(fd<0 || connect(fd,(struct sockaddr*)&a,sizeof(a))!=0){if(fd>=0)(void)close(fd);return NO_INSTANCE;}
    while((got=recv(fd,b,sizeof(b),0))>0)(void)fwrite(b,1,(size_t)got,stdout);
    (void)close(fd);return OK;
}

/* --- local services -------------------------------------------------------------- */
static const char *condition(uint32_t c) {
    return c==AIOS_SERVICE_READY?"ready":c==AIOS_SERVICE_WAITING?"waiting for capacity":c==AIOS_SERVICE_CLOSING?"closing":"unknown";
}
static aios_client *reach(const char *name,uint64_t within,int *rc,char *why,size_t n) {
    aios_client *k=NULL;
    *rc=aios_client_connect(&(aios_client_config){.service=name,.timeout_ns=within},&k,why,n);
    return k;
}
static int by_name(const void *a,const void *b){return strcmp(a,b);}
static int services(void) {
    const char *r=getenv("XDG_RUNTIME_DIR");char directory[256],name[64][AIOS_SERVICE_NAME_MAX+1];size_t n=0;
    DIR *d=r && *r=='/' && snprintf(directory,sizeof(directory),"%s/aios/services",r)<(int)sizeof(directory)?opendir(directory):NULL;
    for(struct dirent *e;d && n<64 && (e=readdir(d));) {
        size_t length=strlen(e->d_name);
        if(length<6 || length-5>AIOS_SERVICE_NAME_MAX || strcmp(e->d_name+length-5,".sock"))continue;
        memcpy(name[n],e->d_name,length-5);name[n++][length-5]=0;
    }
    if(d)(void)closedir(d);
    qsort(name,n,sizeof(name[0]),by_name);
    size_t shown=0;
    for(size_t i=0;i<n;i++) {
        char why[200];int rc;aios_service_info f;
        aios_client *k=reach(name[i],2000*MS,&rc,why,sizeof(why));
        /* Only the remains of a process: whoever takes the name next removes them. */
        if(rc==AIOS_REFUSED && !strncmp(why,"no service answers",18))continue;
        if(!shown++)printf("%-20s %-22s %-12s %s\n","NAME","STATE","CONNECTIONS","TITLE");
        if(!k){printf("%-20s %s\n",name[i],why);continue;}
        (void)aios_client_describe(k,&f);(void)aios_client_close(k);
        char c[32];(void)snprintf(c,sizeof(c),"%u of %u",f.state.connections-1,f.state.connection_limit);
        printf("%-20s %-22s %-12s %s\n",name[i],condition(f.state.condition),c,f.title);
    }
    if(shown)return OK;
    puts("No local service answers. Services belong to applications that offer them (aios/service.h).");
    return NO_INSTANCE;
}
static int service(const char *name) {
    char why[300];int rc;aios_service_info f;aios_client_event e;
    uint64_t from=now_ns();
    aios_client *k=reach(name,5000*MS,&rc,why,sizeof(why));
    if(!k){fprintf(stderr,"%s\n",why);return NO_INSTANCE;}
    const double greeting=(double)(now_ns()-from)/1e6;
    (void)aios_client_describe(k,&f);
    from=now_ns();
    rc=aios_client_ask(k);if(rc==AIOS_OK)rc=aios_client_next(k,2000*MS,&e);
    const double asking=(double)(now_ns()-from)/1e6;
    if(rc==AIOS_OK && e.type==AIOS_CLIENT_STATE)f.state=*(const aios_service_state*)e.data;
    (void)aios_client_close(k);
    printf("%s  (%s)\n",f.name,f.title);
    printf("  %-26s version %u; this tool speaks 1 to %u\n","Protocol",f.protocol,AIOS_SERVICE_PROTOCOL);
    printf("  %-26s %s\n","Software",f.software);
    printf("  %-26s %s, %u lanes granted\n","State",rc==AIOS_OK?condition(f.state.condition):"does not answer",f.state.lanes);
    printf("  %-26s %u of %u, this one included\n","Connections",f.state.connections,f.state.connection_limit);
    printf("  %-26s %u unfinished, at most %u per connection\n","Calls",f.state.calls,f.calls);
    show_size("Longest message",f.message_bytes);
    printf("  %-26s 0x%llx\n","Capabilities",(unsigned long long)f.capabilities);
    printf("  %-26s %.2f ms to connect, %.2f ms to answer\n","Time",greeting,asking);
    return rc==AIOS_OK?OK:FAILED;
}
static int call(int n,char **a) {
    char why[300],*end;int rc;aios_client_event e;uint64_t id;
    if(n<2 || n>3)return usage(stderr);
    errno=0;const unsigned long long operation=strtoull(a[1],&end,0);
    if(!*a[1] || *end || errno || operation>UINT32_MAX)return usage(stderr);
    aios_client *k=reach(a[0],5000*MS,&rc,why,sizeof(why));
    if(!k){fprintf(stderr,"%s\n",why);return NO_INSTANCE;}
    rc=aios_client_call(k,(uint32_t)operation,n==3?a[2]:NULL,n==3?strlen(a[2]):0,5000*MS,&id);
    while(rc==AIOS_OK && (rc=aios_client_next(k,UINT64_MAX,&e))==AIOS_OK) {
        /* Kind 0 is the answer proper; whatever else a service sends goes beside it. */
        if(e.type==AIOS_CLIENT_PIECE && !e.kind)(void)fwrite(e.data,1,e.bytes,stdout);
        else if(e.type==AIOS_CLIENT_PIECE)fprintf(stderr,"[%u] %.*s\n",e.kind,(int)(e.bytes<200?e.bytes:200),(const char*)e.data);
        else if(e.type==AIOS_CLIENT_END)break;
    }
    (void)aios_client_close(k);
    if(rc!=AIOS_OK){fprintf(stderr,"the call was not possible: status %d\n",rc);return FAILED;}
    if(e.outcome==AIOS_CALL_DONE)return OK;
    static const char *const how[]={"","failed","was cancelled","took too long","was refused","is lost: the service has gone"};
    (void)fflush(stdout);
    fprintf(stderr,"the call %s (code %d)\n",e.outcome<=AIOS_CALL_LOST?how[e.outcome]:"ended",e.code);
    return FAILED;
}

/* --- the host ------------------------------------------------------------------ */
static const char *pressure(aios_pressure p) {
    return p==AIOS_PRESSURE_NORMAL?"normal":p==AIOS_PRESSURE_WARNING?"warning":p==AIOS_PRESSURE_CRITICAL?"critical":"unknown";
}
static int measure(aios_resource_sample *s,uint32_t *signals) {
    aios_platform p;aios_host_sampler *h;
    const aios_host_config c={.validity_ns=5000*MS,.min_window_ns=200*MS};
    int rc=aios_host_platform(&p);
    if(rc==AIOS_OK)rc=aios_host_sampler_create(&p,&c,&h);
    if(rc!=AIOS_OK)return rc;
    for(int i=0;i<20;i++) {
        rc=aios_host_sampler_sample(h,s,signals);
        if(rc==AIOS_OK && s->quality!=AIOS_SAMPLE_PENDING)break;
        rest(110*MS);
    }
    (void)aios_host_sampler_destroy(h);
    return rc;
}
static int read_line(const char *path,char *out,size_t n) {
    FILE *f=fopen(path,"re");if(!f)return 0;
    int ok=fgets(out,(int)n,f)!=NULL;(void)fclose(f);
    if(ok)out[strcspn(out,"\n")]=0;
    return ok;
}
/* The control group of this process, cgroup v2 only. */
static int group(char *out,size_t n) {
    FILE *f=fopen("/proc/self/cgroup","re");char line[600];int ok=0;
    while(f && fgets(line,sizeof(line),f))if(!strncmp(line,"0::",3)) {
        line[strcspn(line,"\n")]=0;
        ok=snprintf(out,n,"/sys/fs/cgroup%s",line+3)<(int)n && access(out,R_OK)==0;
    }
    if(f)(void)fclose(f);
    if(ok){struct stat s;char p[700];(void)snprintf(p,sizeof(p),"%s/cgroup.controllers",out);ok=stat(p,&s)==0;}
    return ok;
}
static void group_limit(const char *directory,const char *file,const char *label,int bytes) {
    char path[700],v[128];
    (void)snprintf(path,sizeof(path),"%s/%s",directory,file);
    if(!read_line(path,v,sizeof(v)))printf("  %-26s not available here\n",label);
    else if(!strncmp(v,"max",3))printf("  %-26s no limit\n",label);
    else if(bytes)show_size(label,strtod(v,NULL));
    else if(!strcmp(file,"cpu.max")) {
        char *end;double quota=strtod(v,&end),period=strtod(end,NULL);
        printf("  %-26s %.2f processors\n",label,period>0?quota/period:0);
    } else printf("  %-26s %s\n",label,v);
}
static int resources(const char *name) {
    aios_resource_sample s;uint32_t signals=0;char g[640];
    puts("Host");
    if(measure(&s,&signals)!=AIOS_OK || s.quality!=AIOS_SAMPLE_FRESH)puts("  not measurable");
    else {
        show_size("Memory available",(double)s.available_bytes);
        printf("  %-26s %.2f, busy with other work %.2f\n","Processors",s.capacity_cores,s.external_busy_cores);
        printf("  %-26s %s%s\n","Memory pressure",pressure(s.pressure),signals&AIOS_HOST_SIGNAL_PRESSURE?"":" (the kernel reports none)");
    }
    puts("Limits on this session (control group of aiosctl, set by the operating system)");
    if(!group(g,sizeof(g)))puts("  no cgroup v2 here");
    else {group_limit(g,"memory.max","Memory",1);group_limit(g,"cpu.max","Processors",0);group_limit(g,"pids.max","Processes",0);}
    instance found[64];size_t n=find(name,found,64);
    if(!n)return name?nobody(name):(nobody(NULL),OK);
    puts("Runtime instances (share decided by each instance's own FMS)");
    for(size_t i=0;i<n;i++) {
        const json *j=found[i].state;
        printf(" %s\n",found[i].id);
        printf("  %-26s %.0f of %.0f\n","Lanes",num(j,"entitlement.lanes"),num(j,"lanes.capacity"));
        show_size("Memory budget",num(j,"accounts.budget_bytes"));show_size("Memory in use",num(j,"accounts.total.committed"));
        aios_json_free(found[i].state);
    }
    return OK;
}

/* --- processors ------------------------------------------------------------------- */
static void unknown(const char *label){printf("  %-26s not reported by the system\n",label);}
static int processors(void) {
    aios_topology *t;aios_topology_info i;
    if(aios_topology_create(NULL,&t)!=AIOS_OK || aios_topology_describe(t,&i)!=AIOS_OK){puts("The topology cannot be read.");return FAILED;}
    printf("%s\n",i.name[0]?i.name:"Processor");
    printf("  %-26s %u online of %u, %u for this process\n","Logical processors",i.online,i.present,i.allowed);
    if(i.known&AIOS_TOPOLOGY_CORES)printf("  %-26s %u, %s\n","Cores",i.cores,i.smt==AIOS_SUPPORT_YES?"with several logical processors":"one logical processor each");
    else unknown("Cores");
    if(i.known&AIOS_TOPOLOGY_PACKAGES)printf("  %-26s %u\n","Packages",i.packages);else unknown("Packages");
    if(!(i.known&AIOS_TOPOLOGY_KINDS))unknown("Kinds of core");
    for(uint32_t k=0;k<i.classes;k++) {
        aios_processor_class c;char what[48];if(aios_topology_get_class(t,k,&c)!=AIOS_OK)continue;
        (void)snprintf(what,sizeof(what),"Kind %u%s%s",k,c.name[0]?" ":"",c.name);
        printf("  %-26s %u logical processors",what,c.processors);
        if(c.cores)printf(", %u cores",c.cores);
        if(c.capacity)printf(", capacity %.2f",c.capacity/1024.0);
        puts("");
    }
    if(!(i.known&AIOS_TOPOLOGY_MEMORY))unknown("Memory nodes");
    for(uint32_t k=0;k<i.nodes;k++) {
        aios_topology_node n;char what[48],size[32];if(aios_topology_get_node(t,k,&n)!=AIOS_OK)continue;
        (void)snprintf(what,sizeof(what),"Memory node %u",n.id);size_text((double)n.total_bytes,size,sizeof(size));
        printf("  %-26s %u logical processors, %s\n",what,n.processors,size);
    }
    if(i.quota_cores>0)printf("  %-26s %.2f, shared by all that is in the control group\n","Processor time, at most",i.quota_cores);
    else printf("  %-26s no limit seen\n","Processor time, at most");
    (void)aios_topology_destroy(t);
    return OK;
}

/* --- profiles --------------------------------------------------------------------- */
static int locate(const char *name,char *out,size_t n) {
    if(strchr(name,'/') || strstr(name,".json"))return snprintf(out,n,"%s",name)<(int)n;
    const char *home=getenv("XDG_CONFIG_HOME"),*user=getenv("HOME");char own[400]="";
    if(home && *home=='/')(void)snprintf(own,sizeof(own),"%s/aios/profiles",home);
    else if(user)(void)snprintf(own,sizeof(own),"%s/.config/aios/profiles",user);
    const char *from[]={own,AIOS_SYSCONFDIR "/profiles",AIOS_DATADIR "/profiles",getenv("AIOS_PROFILES")};
    for(int i=0;i<4;i++)if(from[i] && *from[i] && snprintf(out,n,"%s/%s.json",from[i],name)<(int)n && access(out,R_OK)==0)return 1;
    return 0;
}
static int load(const char *name,aios_setup *p) {
    char path[600],error[200];
    if(aios_setup_defaults(p,sizeof(*p))!=AIOS_OK){fputs("the library is older than aiosctl\n",stderr);return 0;}
    if(!name)return 1;
    if(!locate(name,path,sizeof(path))){fprintf(stderr,"no profile \"%s\"\n",name);return 0;}
    if(aios_setup_load(path,p,error,sizeof(error))!=AIOS_OK){fprintf(stderr,"%s: %s\n",path,error);return 0;}
    return 1;
}
static int config(int n,char **a) {
    if(n==1 && !strcmp(a[0],"list")) {
        const char *home=getenv("XDG_CONFIG_HOME"),*user=getenv("HOME");char own[400]="";
        if(home && *home=='/')(void)snprintf(own,sizeof(own),"%s/aios/profiles",home);
        else if(user)(void)snprintf(own,sizeof(own),"%s/.config/aios/profiles",user);
        const char *from[]={own,AIOS_SYSCONFDIR "/profiles",AIOS_DATADIR "/profiles"};
        for(int i=0;i<3;i++) {
            DIR *d=opendir(from[i]);if(!d)continue;
            for(struct dirent *e;(e=readdir(d));){size_t k=strlen(e->d_name);if(k>5 && !strcmp(e->d_name+k-5,".json"))printf("%-20.*s %s\n",(int)k-5,e->d_name,from[i]);}
            closedir(d);
        }
        return OK;
    }
    if((n==1 || n==2) && !strcmp(a[0],"show")) {
        aios_setup all;if(!load(n==2?a[1]:NULL,&all))return FAILED;
        const aios_profile p=all.profile;
        static const char *const where[]={"where the system puts them","on all allowed processors","each on a core of its own","all on one node, with their memory"};
        printf("Profile %s\n  %-26s %u\n  %-26s %u\n",p.name,"Lanes",p.lanes,"Contexts",p.contexts);
        printf("  %-26s %u ready, %u deferrable, %u completions\n","Queues",p.queue_capacity,p.deferrable_capacity,p.async_capacity);
        show_size("Arena",(double)p.arena_bytes);show_size("All runtime memory, at most",(double)p.memory_cap_bytes);
        show_size("Left to the host",(double)p.host_reserve_bytes);show_size("Scratch per lane",(double)p.scratch_bytes);
        show_size("Expected per context",(double)p.context_bytes);
        printf("  %-26s %.2f per lane, %.2f left alone\n","Processors",p.cores_per_lane,p.reserved_cores);
        printf("  %-26s %s","Lanes run",where[all.placement.policy]);
        if(all.placement.reserved_processors)printf(", but %u",all.placement.reserved_processors);
        puts("");
        printf("  %-26s every %.0f ms, valid %.0f ms\n","Measurements",(double)p.sample_interval_ns/1e6,(double)p.sample_validity_ns/1e6);
        printf("  %-26s %s\n","Diagnostics",p.diagnostics?"served to the same user":"off");
        return OK;
    }
    if(n>=2 && !strcmp(a[0],"validate")) {
        int bad=0;
        for(int i=1;i<n;i++) {
            aios_setup p;char error[200]="the library is older than aiosctl";
            int rc=aios_setup_defaults(&p,sizeof(p));
            if(rc==AIOS_OK)rc=aios_setup_load(a[i],&p,error,sizeof(error));
            printf("%s: %s\n",a[i],rc==AIOS_OK?"valid":error);bad|=rc!=AIOS_OK;
        }
        return bad?FAILED:OK;
    }
    return usage(stderr);
}

/* --- an instance of our own --------------------------------------------------------- */
static volatile sig_atomic_t stop;
static void on_signal(int s){(void)s;stop=1;}
static int work(void *user,aios_lane_view *v) {
    uint64_t *sum=user,*w=v->scratch;size_t n=v->scratch_bytes/sizeof(*w);
    for(size_t i=0;i<n;i++)w[i]=*sum+i;
    for(size_t i=0;i<n;i++)*sum+=w[i];
    v->operations=1;return AIOS_TASK_DONE;
}
static int echo(void *user,aios_call *q,aios_lane_view *v) {
    aios_call_info c;uint32_t piece;(void)user;(void)v;
    int rc=aios_call_describe(q,&c);
    if(rc!=AIOS_OK || aios_call_piece_bytes(q,&piece)!=AIOS_OK)return AIOS_INVALID;
    if(c.operation!=1)return AIOS_INVALID;
    if(c.bytes>piece)return AIOS_OVERFLOW;                /* it asked for shorter pieces than it sends */
    rc=aios_call_answer(q,0,c.data,c.bytes);
    return rc==AIOS_BUSY?AIOS_TASK_DEFER:rc;
}
/* Runs made-up work until the time is over, a signal comes, or limit runs are done. */
static int exercise(const aios_setup *setup,uint64_t for_ns,uint64_t limit,int serve,uint64_t *done) {
    aios_instance *i;aios_instance_parts p;aios_service *offered=NULL;*done=0;
    const aios_profile *profile=&setup->profile;
    int rc=aios_instance_open_setup(setup,&i);if(rc!=AIOS_OK)return rc;
    (void)aios_instance_get(i,&p);
    if(profile->diagnostics && !p.diagnostics) {
        puts("It is not visible to other programs: no usable runtime directory (XDG_RUNTIME_DIR).");(void)fflush(stdout);
    }
    if(serve) {
        const aios_service_config s={.name="demo",.title="Echo service of aiosctl demo",.connections=2,.message_bytes=4096,.serve=echo};
        int off=aios_service_create(&p,&s,&offered);
        if(off!=AIOS_OK)printf("The service \"demo\" is not offered: %s.\n",off==AIOS_BUSY?"another process has the name":"no usable runtime directory, or no memory");
        (void)fflush(stdout);
    }
    static uint64_t sums[64];aios_drone c[64];
    const uint32_t mine=profile->contexts>2*(uint32_t)serve?profile->contexts-2*(uint32_t)serve:1;
    uint32_t want=mine<8?mine:8,n=0;uint64_t end=now_ns()+for_ns;
    while(!stop && now_ns()<end && *done<limit) {
        if(n<want && aios_context_admit(p.authority,&(aios_context_config){profile->context_bytes/2},&c[n])==AIOS_OK){n++;continue;}
        aios_request_spec r;memset(&r,0,sizeof(r));aios_request id;
        for(uint32_t k=0;k<n;k++) {
            r.context=c[k];r.run=work;r.user=&sums[k];r.width=1;r.flags=AIOS_TASK_ORDERED;
            (void)aios_async_submit(p.async,&r,&id);
        }
        aios_completion d[16];uint32_t got;
        while(aios_async_take(p.async,d,16,50*MS,&got)==AIOS_OK)
            for(uint32_t k=0;k<got;k++)if(d[k].outcome==AIOS_TASK_COMPLETED)++*done;
        if(limit==UINT64_MAX)rest(20*MS);
    }
    if(offered)rc=aios_service_close(offered,1,10000*MS);
    /* Whatever is still queued is cancelled, taken, and only then the contexts go. */
    (void)aios_async_close(p.async,AIOS_POOL_CANCEL);
    aios_async_stats s;
    while(aios_async_get_stats(p.async,&s)==AIOS_OK && s.pending+s.ready) {
        aios_completion d[16];uint32_t got;(void)aios_async_take(p.async,d,16,1000*MS,&got);
    }
    for(uint32_t k=0;k<n && rc==AIOS_OK;k++)rc=aios_context_retire(p.authority,c[k]);
    int closed=aios_instance_close(i,1);
    return rc!=AIOS_OK?rc:closed;
}
static int demo(int n,char **a) {
    const char *profile=NULL;double seconds=30;
    for(int i=0;i<n;i++) {
        if(!strcmp(a[i],"--profile") && i+1<n)profile=a[++i];
        else if(!strcmp(a[i],"--seconds") && i+1<n)seconds=strtod(a[++i],NULL);
        else return usage(stderr);
    }
    aios_setup p;if(!load(profile,&p))return FAILED;
    if(!(seconds>0 && seconds<=86400))return usage(stderr);
    strcpy(p.profile.name,"demo");
    printf("Instance \"demo\" in this process (%ld), for %.0f s. Its work is made up.\n",(long)getpid(),seconds);
    (void)fflush(stdout);
    signal(SIGINT,on_signal);signal(SIGTERM,on_signal);
    uint64_t done;int rc=exercise(&p,(uint64_t)(seconds*1e9),UINT64_MAX,1,&done);
    printf("%llu runs, closed %s\n",(unsigned long long)done,rc==AIOS_OK?"cleanly":"with an error");
    return rc==AIOS_OK?OK:FAILED;
}

/* --- doctor ----------------------------------------------------------------------------- */
static int bad;
static void result(int ok,const char *what,const char *detail) {
    printf("  %-6s %-30s %s\n",ok>0?"ok":ok<0?"note":"FAIL",what,detail);
    if(!ok)bad=1;
}
static int doctor(void) {
    char t[200],g[640];
    puts("Installation");
    (void)snprintf(t,sizeof(t),"library %s, tool %s",aios_version(),AIOS_VERSION_STRING);
    result(!strcmp(aios_version(),AIOS_VERSION_STRING)?1:-1,"Versions",t);
    (void)snprintf(t,sizeof(t),"library %u, tool %u",aios_abi_version(),AIOS_ABI_VERSION);
    result(aios_abi_version()==AIOS_ABI_VERSION,"ABI",t);
    puts("Host");
    aios_resource_sample s;uint32_t signals=0;int rc=measure(&s,&signals);
    result(rc==AIOS_OK && (signals&AIOS_HOST_SIGNAL_MEMORY),"Memory measurement",rc==AIOS_OK?"readable":"unreadable: no work would be permitted");
    result(rc==AIOS_OK && (signals&AIOS_HOST_SIGNAL_CPU),"Processor measurement",rc==AIOS_OK?"readable":"unreadable: no work would be permitted");
    result(signals&AIOS_HOST_SIGNAL_PRESSURE?1:-1,"Memory pressure signal",signals&AIOS_HOST_SIGNAL_PRESSURE?"PSI":"the kernel reports none; available memory still counts");
    int v2=group(g,sizeof(g));
    result(v2?1:-1,"Control groups",v2?"version 2, limits are respected":"no version 2; container limits are not seen");
    char d[256];int dir=socket_directory(d,sizeof(d));
    result(dir?1:-1,"Runtime directory",dir?d:"XDG_RUNTIME_DIR is not set; diagnostics are not served");
    puts("Runtime (a test instance inside aiosctl)");
    aios_setup p;(void)aios_setup_defaults(&p,sizeof(p));strcpy(p.profile.name,"doctor");p.profile.sample_interval_ns=100*MS;
    p.profile.host_reserve_bytes=0;p.profile.diagnostics=0;
    uint64_t done;rc=exercise(&p,10000*MS,100,0,&done);
    (void)snprintf(t,sizeof(t),"%llu callbacks",(unsigned long long)done);
    result(done>=100,"Admission and execution",done>=100?t:"not permitted within 10 s: the host is busy or short of memory");
    (void)snprintf(t,sizeof(t),"status %d",rc);
    result(rc==AIOS_OK,"Clean shutdown",rc==AIOS_OK?"nothing left behind":t);
    puts(bad?"The runtime cannot work here as it is.":"The runtime works here.");
    return bad?FAILED:OK;
}
int main(int n,char **a) {
    if(n<2)return usage(stderr);
    const char *c=a[1],*name=n==3?a[2]:NULL;
    if(!strcmp(c,"help") || !strcmp(c,"--help") || !strcmp(c,"-h"))return usage(stdout);
    if(!strcmp(c,"config"))return config(n-2,a+2);
    if(!strcmp(c,"demo"))return demo(n-2,a+2);
    if(!strcmp(c,"call"))return call(n-2,a+2);
    if(!strcmp(c,"sessions") || !strcmp(c,"session") || !strcmp(c,"web")) {
        const int rc=(c[0]=='w'?ctl_web:c[7]?ctl_sessions:ctl_session)(n-2,a+2);
        return rc==USAGE?usage(stderr):rc;
    }
    if(!strcmp(c,"inventory") || !strcmp(c,"reconcile")) {
        const int rc=(c[0]=='i'?ctl_inventory:ctl_reconcile)(n-2,a+2);
        return rc==USAGE?usage(stderr):rc;
    }
    if(n>3)return usage(stderr);
    if(!strcmp(c,"services") && !name)return services();
    if(!strcmp(c,"service") && name)return service(name);
    if(!strcmp(c,"version") || !strcmp(c,"--version")) {
        printf("aiosctl %s\nlibaios %s, ABI %u%s\n",AIOS_VERSION_STRING,aios_version(),aios_abi_version(),
               aios_abi_version()==AIOS_ABI_VERSION?"":" (built for another ABI)");
        return OK;
    }
    if(!strcmp(c,"doctor") && !name)return doctor();
    if(!strcmp(c,"processors") && !name)return processors();
    if(!strcmp(c,"resources"))return resources(name);
    if(!strcmp(c,"snapshot"))return snapshot(name);
    if(!strcmp(c,"status") || !strcmp(c,"contexts") || !strcmp(c,"lanes") || !strcmp(c,"memory") || !strcmp(c,"devices") || !strcmp(c,"workloads"))
        return inspect(c,name);
    return usage(stderr);
}
