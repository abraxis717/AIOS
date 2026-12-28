/* The Linux collector: files of sysfs, /proc and the control groups, and through
   linux_graphics.c what graphics drivers say. Only reads. What is missing is said to be
   missing, and why. The processors come from topology.h, which existed before. */
#define _GNU_SOURCE
#include "linux_inventory.h"
#include "linux_parse.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static uint64_t now(void){struct timespec t;(void)clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec;}
int scan_late(scan *s) {
    if(now()-s->began<=s->g->limits.deadline_ns)return 0;
    s->g->info.truncated|=s->g->part|AIOS_INVENTORY_CUT_TIME;
    return 1;
}

/* --- files --------------------------------------------------------------------------- */
int scan_path(const scan *s,char *out,size_t room,const char *tree,const char *name) {
    const char *top=s->root;
    int n;
    if(top)n=snprintf(out,room,"%s/%s/%s",top,tree,name);
    else if(!strcmp(tree,"cgroup"))n=snprintf(out,room,"/sys/fs/cgroup/%s",name);
    else n=snprintf(out,room,"/%s/%s",tree,name);
    return n>=0 && (size_t)n<room?0:-1;
}
static file_state because(int error) {
    return error==ENOENT || error==ENOTDIR || error==ENODEV || error==ENXIO?FILE_ABSENT:error==EACCES || error==EPERM?FILE_DENIED:FILE_FAILED;
}
static void opened(scan *s,int by) {
    s->open=(uint32_t)((int)s->open+by);
    if(s->open>s->g->info.peak_descriptors)s->g->info.peak_descriptors=s->open;
}
file_state scan_bytes(scan *s,const char *path,unsigned char *out,size_t room,size_t *n) {
    *n=0;
    /* A device or a pipe in a recorded tree must not make this wait. */
    const int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOCTTY|O_NONBLOCK);
    if(fd<0)return because(errno);
    opened(s,1);s->g->info.files++;
    struct stat st;file_state state=FILE_GOT;
    if(fstat(fd,&st)!=0 || !S_ISREG(st.st_mode))state=FILE_FAILED;
    while(state==FILE_GOT) {
        const ssize_t got=read(fd,out+*n,room-*n);
        if(got<0 && errno==EINTR)continue;
        if(got<0)state=because(errno);
        if(got<=0)break;
        *n+=(size_t)got;
        if(*n==room){char more;if(read(fd,&more,1)>0)state=FILE_CUT;break;}
    }
    (void)close(fd);opened(s,-1);
    if(*n>s->g->info.largest_response)s->g->info.largest_response=*n;
    return state;
}
static file_state read_name(scan *s,const char *tree,const char *name) {
    char path[SCAN_PATH];size_t n;
    s->text[0]=0;
    if(scan_path(s,path,sizeof(path),tree,name)!=0)return FILE_FAILED;
    const file_state state=scan_bytes(s,path,(unsigned char*)s->text,sizeof(s->text)-1,&n);
    while(n && (s->text[n-1]=='\n' || !s->text[n-1]))n--;
    s->text[n]=0;
    return state;
}
file_state scan_read(scan *s,const char *tree,const char *format,...) {
    char name[SCAN_PATH];va_list v;
    va_start(v,format);const int n=vsnprintf(name,sizeof(name),format,v);va_end(v);
    return n<0 || (size_t)n>=sizeof(name)?FILE_FAILED:read_name(s,tree,name);
}
uint32_t scan_state(file_state s) {
    return s==FILE_DENIED?AIOS_FACT_DENIED:s==FILE_CUT?AIOS_FACT_TRUNCATED:AIOS_FACT_UNAVAILABLE;
}
const char *scan_reason(file_state s) {
    return s==FILE_ABSENT?"the system has no such file":s==FILE_DENIED?"this process may not read it":s==FILE_CUT?"longer than may be read":"reading it failed";
}
int scan_whole(const char *text,uint64_t *value) {
    int base=10;uint64_t v=0;
    if(text[0]=='0' && text[1]=='x'){base=16;text+=2;}
    if(!*text)return -1;
    for(;*text;text++) {
        const int c=tolower((unsigned char)*text),digit=c>='0' && c<='9'?c-'0':base==16 && c>='a' && c<='f'?c-'a'+10:-1;
        if(digit<0 || v>(UINT64_MAX-(uint64_t)digit)/(uint64_t)base)return -1;
        v=v*(uint64_t)base+(uint64_t)digit;
    }
    *value=v;return 0;
}
void scan_number(scan *s,uint32_t node,const char *fact,const char *unit,const char *source,uint32_t scope,const char *format,...) {
    char name[SCAN_PATH];va_list v;uint64_t value;
    va_start(v,format);const int n=vsnprintf(name,sizeof(name),format,v);va_end(v);
    const file_state state=n<0 || (size_t)n>=sizeof(name)?FILE_FAILED:read_name(s,"sys",name);
    if(state!=FILE_GOT)aios_graph_missing(s->g,node,fact,scan_state(state),source,scope,scan_reason(state));
    else if(scan_whole(s->text,&value)!=0)aios_graph_missing(s->g,node,fact,AIOS_FACT_CONTRADICTORY,source,scope,"it is not a number");
    else aios_graph_number(s->g,node,fact,value,unit,source,scope);
}
/* Heapsort: qsort can not be told where the names are, and a variable of the thread for it
   would make the library depend on the loader. */
static void sift(const char *names,uint32_t *at,uint32_t from,uint32_t count) {
    for(uint32_t child;(child=2*from+1)<count;from=child) {
        if(child+1<count && strcmp(names+at[child],names+at[child+1])<0)++child;
        if(strcmp(names+at[from],names+at[child])>=0)return;
        const uint32_t held=at[from];at[from]=at[child];at[child]=held;
    }
}
static void sort_names(const char *names,uint32_t *at,uint32_t count) {
    for(uint32_t i=count/2;i>0;--i)sift(names,at,i-1,count);
    for(uint32_t end=count;end>1;--end) {
        const uint32_t held=at[0];at[0]=at[end-1];at[end-1]=held;
        sift(names,at,0,end-1);
    }
}
listing scan_list(scan *s,const char *path) {
    listing l={.state=FILE_GOT};
    DIR *d=opendir(path);
    if(!d){l.state=because(errno);return l;}
    opened(s,1);s->g->info.files++;
    size_t room=0,used=0;uint32_t slots=0;
    for(struct dirent *e;(e=readdir(d));) {
        const size_t n=strlen(e->d_name)+1;
        if(e->d_name[0]=='.')continue;
        if(l.count==s->g->limits.entries){l.state=FILE_CUT;break;}
        if(used+n>room) {
            const size_t want=room?room*2:4096;
            char *more=realloc(l.names,want);
            if(!more){l.state=FILE_CUT;break;}
            aios_graph_work(s->g,want-room,0);l.names=more;l.bytes+=want-room;room=want;
        }
        if(l.count==slots) {
            const uint32_t want=slots?slots*2:128;
            uint32_t *more=realloc(l.at,want*sizeof(*more));
            if(!more){l.state=FILE_CUT;break;}
            aios_graph_work(s->g,(want-slots)*sizeof(*more),0);l.at=more;l.bytes+=(want-slots)*sizeof(*more);slots=want;
        }
        memcpy(l.names+used,e->d_name,n);l.at[l.count++]=(uint32_t)used;used+=n;
    }
    (void)closedir(d);opened(s,-1);
    sort_names(l.names,l.at,l.count);
    if(l.state==FILE_CUT)aios_graph_cut(s->g);
    return l;
}
void scan_release(scan *s,listing *l){aios_graph_work(s->g,0,l->bytes);free(l->names);free(l->at);*l=(listing){0};}
int scan_resolve(scan *s,const char *name,char *out,size_t room) {
    char path[SCAN_PATH],real[PATH_MAX];
    if(scan_path(s,path,sizeof(path),"sys",name)!=0 || !realpath(path,real))return -1;
    const size_t n=strlen(s->base);
    if(strncmp(real,s->base,n) || real[n]!='/')return -1;       /* out of the tree */
    return (size_t)snprintf(out,room,"%s",real+n+1)<room?0:-1;
}
int scan_there(scan *s,const char *tree,const char *name) {
    char path[SCAN_PATH];struct stat st;
    return scan_path(s,path,sizeof(path),tree,name)==0 && stat(path,&st)==0;
}
int scan_pci_address(const char *t) {
    int n=0;
    while(isxdigit((unsigned char)t[n]))n++;
    if(n<4 || n>8 || t[n]!=':')return 0;
    t+=n+1;
    return isxdigit((unsigned char)t[0]) && isxdigit((unsigned char)t[1]) && t[2]==':' && isxdigit((unsigned char)t[3]) &&
           isxdigit((unsigned char)t[4]) && t[5]=='.' && t[6]>='0' && t[6]<='7' && !t[7];
}

/* --- the machine as a whole ------------------------------------------------------------- */
static void set_fact(scan *s,uint32_t node,const char *number,const char *set,const char *file,const char *source,uint32_t scope) {
    uint32_t count;
    const file_state f=scan_read(s,"sys","devices/system/cpu/%s",file);
    if(f!=FILE_GOT || aios_linux_parse_list(s->text,s->set,sizeof(s->set),&count)!=0) {
        aios_graph_missing(s->g,node,number,f==FILE_GOT?AIOS_FACT_CONTRADICTORY:scan_state(f),source,scope,f==FILE_GOT?"it is not a list of numbers":scan_reason(f));
        return;
    }
    aios_graph_number(s->g,node,number,count,"logical processors",source,scope);
    if(set)aios_graph_text(s->g,node,set,s->text,source,scope);
}
static void machine(scan *s) {
    aios_inventory *g=s->g;uint64_t kib;
    const uint32_t m=aios_graph_node(g,AIOS_UNIT_MACHINE,NONE,"machine","");
    aios_graph_address(g,m,AIOS_ADDRESS_INVENTORY,"","");
    aios_graph_text(g,m,"os.name","linux","the collector",AIOS_SCOPE_BOOT);
    file_state f=scan_read(s,"proc","sys/kernel/arch");
    if(f==FILE_GOT && s->text[0])aios_graph_text(g,m,"machine.architecture",s->text,"/proc/sys/kernel/arch",AIOS_SCOPE_HARDWARE);
    else aios_graph_missing(g,m,"machine.architecture",scan_state(f),"/proc/sys/kernel/arch",AIOS_SCOPE_HARDWARE,"older kernels have no such file");
    f=scan_read(s,"proc","sys/kernel/osrelease");
    if(f==FILE_GOT && s->text[0])aios_graph_text(g,m,"os.release",s->text,"/proc/sys/kernel/osrelease",AIOS_SCOPE_BOOT);
    /* The first processor is at the top; the rest is not needed. */
    f=scan_read(s,"proc","cpuinfo");
    char *const line=s->line;const size_t room=sizeof(s->line);
    static const char cpuinfo[]="/proc/cpuinfo, first processor";
    if(f!=FILE_GOT && f!=FILE_CUT)aios_graph_missing(g,m,"cpu.isa",scan_state(f),cpuinfo,AIOS_SCOPE_HARDWARE,scan_reason(f));
    else {
        if(aios_linux_parse_text(s->text,"model name",line,room)==0)aios_graph_text(g,m,"cpu.model",line,cpuinfo,AIOS_SCOPE_HARDWARE);
        const int x86=aios_linux_parse_text(s->text,"flags",line,room)==0;
        if(x86 || aios_linux_parse_text(s->text,"Features",line,room)==0)aios_graph_text(g,m,"cpu.isa",line,cpuinfo,AIOS_SCOPE_HARDWARE);
        else aios_graph_missing(g,m,"cpu.isa",AIOS_FACT_UNAVAILABLE,cpuinfo,AIOS_SCOPE_HARDWARE,"no line of features");
        if(x86) {
            const char *at=line;int found=0;
            while((at=strstr(at,"hypervisor"))){found|=(at==line || at[-1]==' ') && (!at[10] || at[10]==' ');at+=10;}
            aios_graph_derived(g,m,"machine.virtual",(uint64_t)found,"",cpuinfo,AIOS_SCOPE_BOOT,
                found?"the processor has the flag that hypervisors set":"the processor does not have the flag that hypervisors set");
        } else aios_graph_missing(g,m,"machine.virtual",AIOS_FACT_UNAVAILABLE,cpuinfo,AIOS_SCOPE_BOOT,"this architecture has no flag for it");
    }
    f=scan_read(s,"proc","meminfo");
    if(aios_linux_parse_key(s->text,"MemTotal",&kib)==0)aios_graph_number(g,m,"memory.bytes",kib*1024,"bytes","/proc/meminfo",AIOS_SCOPE_BOOT);
    else aios_graph_missing(g,m,"memory.bytes",scan_state(f),"/proc/meminfo",AIOS_SCOPE_BOOT,scan_reason(f));
    if(aios_linux_parse_key(s->text,"MemAvailable",&kib)==0)aios_graph_number(g,m,"memory.available_bytes",kib*1024,"bytes","/proc/meminfo",AIOS_SCOPE_MOMENT);
    set_fact(s,m,"cpu.maximum",NULL,"possible","cpu/possible",AIOS_SCOPE_BOOT);
    set_fact(s,m,"cpu.present",NULL,"present","cpu/present",AIOS_SCOPE_BOOT);
    set_fact(s,m,"cpu.online","cpu.online_set","online","cpu/online",AIOS_SCOPE_BOOT);
}

/* --- processors, caches, memory nodes --------------------------------------------------------- */
static int native(scan *s,uint32_t cpu,const char *name,uint64_t *value) {
    return scan_read(s,"sys","devices/system/cpu/cpu%u/topology/%s",cpu,name)==FILE_GOT && scan_whole(s->text,value)==0 && *value<UINT32_MAX?0:-1;
}
static void caches(scan *s,uint32_t m,uint32_t cpu,uint32_t package) {
    aios_inventory *g=s->g;
    static const char source[]="cpu/cache";
    uint32_t index=0;
    for(;index<SCAN_CACHES;index++) {
        if(s->cache[index][cpu]!=NONE) {   /* another one that shares it has described it */
            aios_graph_relate(g,AIOS_RELATION_SHARES,s->processor[cpu],s->cache[index][cpu],0);continue;
        }
        uint64_t level;uint32_t sharing;char type[24],key[64];
        const file_state f=scan_read(s,"sys","devices/system/cpu/cpu%u/cache/index%u/level",cpu,index);
        if(f==FILE_ABSENT)break;
        if(f!=FILE_GOT || scan_whole(s->text,&level)!=0 || level>9)continue;
        if(scan_read(s,"sys","devices/system/cpu/cpu%u/cache/index%u/type",cpu,index)!=FILE_GOT || strlen(s->text)>=sizeof(type))continue;
        for(size_t i=0;;i++){type[i]=(char)tolower((unsigned char)s->text[i]);if(!type[i])break;}
        const file_state shared=scan_read(s,"sys","devices/system/cpu/cpu%u/cache/index%u/shared_cpu_list",cpu,index);
        const int good=shared==FILE_GOT && aios_linux_parse_list(s->text,s->set,sizeof(s->set),&sharing)==0 && s->set[cpu];
        if(!good){memset(s->set,0,sizeof(s->set));s->set[cpu]=1;sharing=1;}
        uint32_t first=0;
        while(!s->set[first])first++;
        /* One that covers more than a package belongs to the machine. */
        uint32_t in=package;uint64_t p,own;
        if(sharing>1 && package!=NONE && native(s,cpu,"physical_package_id",&own)==0)
            for(uint32_t i=0;i<AIOS_TOPOLOGY_PROCESSORS && in!=m;i++)
                if(s->set[i] && i!=cpu && (native(s,i,"physical_package_id",&p)!=0 || p!=own))in=m;
        (void)snprintf(key,sizeof(key),"L%u-%s-cpu%u",(unsigned)level,type,first);
        const uint32_t c=aios_graph_node(g,AIOS_UNIT_CACHE,in==NONE?m:in,key,"");
        aios_graph_address(g,c,AIOS_ADDRESS_INVENTORY,source,"used by what runs on the processors that share it");
        aios_graph_number(g,c,"cache.level",level,"",source,AIOS_SCOPE_HARDWARE);
        aios_graph_text(g,c,"cache.type",type,source,AIOS_SCOPE_HARDWARE);
        if(good) {
            char *text=malloc(SCAN_TEXT/8);
            if(text && aios_graph_set_text(s->set,sizeof(s->set),text,SCAN_TEXT/8)==0)aios_graph_text(g,c,"cache.shared_by",text,source,AIOS_SCOPE_BOOT);
            free(text);
            aios_graph_number(g,c,"cache.sharing",sharing,"logical processors",source,AIOS_SCOPE_BOOT);
        } else aios_graph_missing(g,c,"cache.sharing",shared==FILE_GOT?AIOS_FACT_CONTRADICTORY:scan_state(shared),source,AIOS_SCOPE_BOOT,
            shared==FILE_GOT?"the list of those that share it does not contain the processor it was read from":scan_reason(shared));
        for(uint32_t i=0;i<AIOS_TOPOLOGY_PROCESSORS;i++)if(s->set[i])s->cache[index][i]=c;
        const file_state size=scan_read(s,"sys","devices/system/cpu/cpu%u/cache/index%u/size",cpu,index);
        uint64_t bytes=0,scale=1;const size_t n=strlen(s->text);
        if(n && (s->text[n-1]=='K' || s->text[n-1]=='M')){scale=s->text[n-1]=='K'?1024:1048576;s->text[n-1]=0;}
        if(size==FILE_GOT && scan_whole(s->text,&bytes)==0 && bytes && bytes<=(UINT64_C(1)<<40)/scale)aios_graph_number(g,c,"cache.bytes",bytes*scale,"bytes",source,AIOS_SCOPE_HARDWARE);
        else aios_graph_missing(g,c,"cache.bytes",scan_state(size),source,AIOS_SCOPE_HARDWARE,"no size is reported");
        scan_number(s,c,"cache.line_bytes","bytes",source,AIOS_SCOPE_HARDWARE,"devices/system/cpu/cpu%u/cache/index%u/coherency_line_size",cpu,index);
        scan_number(s,c,"cache.ways","ways",source,AIOS_SCOPE_HARDWARE,"devices/system/cpu/cpu%u/cache/index%u/ways_of_associativity",cpu,index);
        aios_graph_relate(g,AIOS_RELATION_SHARES,s->processor[cpu],c,0);
    }
    if(!index)aios_graph_missing(g,m,"cache.levels",AIOS_FACT_UNAVAILABLE,source,AIOS_SCOPE_HARDWARE,"the system describes no caches for at least one processor");
}
static void processors(scan *s) {
    aios_inventory *g=s->g;
    const uint32_t m=0;
    char sys[SCAN_PATH],proc[SCAN_PATH],group[SCAN_PATH];
    aios_topology *t;aios_topology_info i;
    if(scan_path(s,sys,sizeof(sys),"sys","devices")!=0 || scan_path(s,proc,sizeof(proc),"proc","")!=0 || scan_path(s,group,sizeof(group),"cgroup","")!=0)return;
    if(aios_topology_create(&(aios_topology_config){sys,proc,group},&t)!=AIOS_OK){aios_graph_cut(g);return;}
    (void)aios_topology_describe(t,&i);
    aios_graph_work(g,i.online*sizeof(aios_processor),i.online*sizeof(aios_processor));
    if(i.known&AIOS_TOPOLOGY_ALLOWED)aios_graph_number(g,m,"cpu.allowed",i.allowed,"logical processors","Cpus_allowed_list",AIOS_SCOPE_PROCESS);
    else aios_graph_missing(g,m,"cpu.allowed",AIOS_FACT_UNAVAILABLE,"Cpus_allowed_list",AIOS_SCOPE_PROCESS,"the system does not say");
    if(i.quota_cores>0)aios_graph_number(g,m,"cpu.quota",(uint64_t)(i.quota_cores*1000+0.5),"thousandths of a processor's time","cpu.max",AIOS_SCOPE_PROCESS);
    else aios_graph_missing(g,m,"cpu.quota",AIOS_FACT_UNAVAILABLE,"cpu.max",AIOS_SCOPE_PROCESS,"no limit is seen in the control groups, version 2, of this process");
    if(i.known&AIOS_TOPOLOGY_PACKAGES)aios_graph_derived(g,m,"cpu.packages",i.packages,"packages","physical_package_id",AIOS_SCOPE_HARDWARE,"of the processors that are online");
    else aios_graph_missing(g,m,"cpu.packages",AIOS_FACT_UNAVAILABLE,"physical_package_id",AIOS_SCOPE_HARDWARE,"the system does not say");
    if(i.known&AIOS_TOPOLOGY_CORES)aios_graph_derived(g,m,"cpu.cores",i.cores,"cores","core_cpus_list",AIOS_SCOPE_HARDWARE,"of the processors that are online");
    else aios_graph_missing(g,m,"cpu.cores",AIOS_FACT_UNAVAILABLE,"core_cpus_list",AIOS_SCOPE_HARDWARE,"the system does not say, or contradicts itself");
    if(!(i.known&AIOS_TOPOLOGY_KINDS))aios_graph_missing(g,m,"cpu.classes",AIOS_FACT_UNAVAILABLE,"cpu_core, cpu_capacity",AIOS_SCOPE_HARDWARE,"the system does not tell kinds of cores apart");
    else aios_graph_derived(g,m,"cpu.classes",i.classes,"kinds of core","cpu_core, cpu_capacity",AIOS_SCOPE_HARDWARE,"the kinds that are listed");
    uint32_t class[AIOS_TOPOLOGY_CLASSES],node[AIOS_TOPOLOGY_NODES];
    for(uint32_t k=0;k<i.classes;k++) {
        aios_processor_class c;char key[32];
        (void)aios_topology_get_class(t,k,&c);
        if(!c.name[0])(void)snprintf(key,sizeof(key),"capacity-%u",c.capacity);else (void)snprintf(key,sizeof(key),"%s",c.name);
        class[k]=aios_graph_node(g,AIOS_UNIT_CORE_CLASS,m,key,"");
        aios_graph_address(g,class[k],AIOS_ADDRESS_AFFINITY,"sched_setaffinity","by its processors");
        aios_graph_number(g,class[k],"class.processors",c.processors,"logical processors","cpu_core, cpu_capacity",AIOS_SCOPE_BOOT);
        if(c.capacity)aios_graph_number(g,class[k],"class.capacity",c.capacity,"of 1024","cpu_capacity",AIOS_SCOPE_HARDWARE);
    }
    if(!i.nodes)aios_graph_missing(g,m,"memory.nodes",AIOS_FACT_UNAVAILABLE,"system/node",AIOS_SCOPE_BOOT,"the system does not say");
    else aios_graph_number(g,m,"memory.nodes",i.nodes,"memory nodes","system/node",AIOS_SCOPE_BOOT);
    if(i.nodes==AIOS_TOPOLOGY_NODES)aios_graph_cut(g);
    for(uint32_t k=0;k<i.nodes;k++) {
        aios_topology_node n;char key[32];
        (void)aios_topology_get_node(t,k,&n);
        (void)snprintf(key,sizeof(key),"node%u",n.id);
        node[k]=aios_graph_node(g,AIOS_UNIT_MEMORY_NODE,m,key,"");
        aios_graph_address(g,node[k],AIOS_ADDRESS_SUBDEVICE,"mbind","a preference or rule for where memory is taken from");
        aios_graph_number(g,node[k],"memory.bytes",n.total_bytes,"bytes","node/meminfo",AIOS_SCOPE_BOOT);
        aios_graph_number(g,node[k],"memory.free_bytes",n.free_bytes,"bytes","node/meminfo",AIOS_SCOPE_MOMENT);
        aios_graph_number(g,node[k],"memory.processors",n.processors,"logical processors","node/cpulist",AIOS_SCOPE_BOOT);
        aios_graph_relate(g,AIOS_RELATION_BACKED,node[k],m,0);
    }
    for(uint32_t k=0;k<i.nodes;k++) {      /* one number for each node that is online, in their order */
        aios_topology_node n;const char *at;uint32_t to=0;
        (void)aios_topology_get_node(t,k,&n);
        const file_state f=scan_read(s,"sys","devices/system/node/node%u/distance",n.id);
        for(at=s->text;f==FILE_GOT && *at;to++) {
            char *end;const unsigned long d=strtoul(at,&end,10);
            if(end==at)break;
            if(to<i.nodes && d<=255)aios_graph_relate(g,AIOS_RELATION_DISTANCE,node[k],node[to],(uint32_t)d);
            at=end;while(*at==' ')at++;
        }
        if(f!=FILE_GOT)aios_graph_missing(g,node[k],"memory.distance",scan_state(f),"node/distance",AIOS_SCOPE_HARDWARE,scan_reason(f));
        else if(to!=i.nodes)aios_graph_missing(g,node[k],"memory.distance",AIOS_FACT_CONTRADICTORY,"node/distance",AIOS_SCOPE_HARDWARE,"not one distance for each node");
    }
    for(uint32_t k=0;k<i.online && !scan_late(s);k++) {
        aios_processor p;char key[48];uint64_t id;
        (void)aios_topology_processor(t,k,&p);
        uint32_t in=m,package=NONE,core=NONE;
        if(p.package!=AIOS_TOPOLOGY_NONE && native(s,p.id,"physical_package_id",&id)==0) {
            (void)snprintf(key,sizeof(key),"package%u",(unsigned)id);
            in=package=aios_graph_node(g,AIOS_UNIT_PACKAGE,m,key,"");
            aios_graph_address(g,package,AIOS_ADDRESS_AFFINITY,"sched_setaffinity","by its processors");
            if(native(s,p.id,"die_id",&id)==0) {
                (void)snprintf(key,sizeof(key),"die%u",(unsigned)id);
                in=aios_graph_node(g,AIOS_UNIT_DIE,package,key,"");
                aios_graph_address(g,in,AIOS_ADDRESS_AFFINITY,"sched_setaffinity","by its processors");
            } else aios_graph_missing(g,package,"package.dies",AIOS_FACT_UNAVAILABLE,"die_id",AIOS_SCOPE_HARDWARE,"the system does not say");
        }
        if(p.core!=AIOS_TOPOLOGY_NONE) {
            /* Named by its first processor: numbers of cores repeat, and have gaps. */
            aios_processor first=p;
            for(uint32_t j=0;j<k;j++){(void)aios_topology_processor(t,j,&first);if(first.core==p.core)break;first=p;}
            if(first.id!=p.id && s->processor[first.id]!=NONE)core=g->node[s->processor[first.id]].parent;
            else {
                (void)snprintf(key,sizeof(key),"cpu%u",p.id);
                core=aios_graph_node(g,AIOS_UNIT_CORE,in,key,"");
                aios_graph_address(g,core,AIOS_ADDRESS_AFFINITY,"sched_setaffinity","by its processors");
                if(native(s,p.id,"core_id",&id)==0)aios_graph_number(g,core,"core.id",id,"","core_id",AIOS_SCOPE_HARDWARE);
                if(p.processor_class<i.classes)aios_graph_relate(g,AIOS_RELATION_CLASS,core,class[p.processor_class],0);
            }
        }
        (void)snprintf(key,sizeof(key),"cpu%u",p.id);
        const uint32_t cpu=aios_graph_node(g,AIOS_UNIT_PROCESSOR,core==NONE?in:core,key,"");
        s->processor[p.id]=cpu;
        aios_graph_address(g,cpu,p.allowed?AIOS_ADDRESS_AFFINITY:AIOS_ADDRESS_INVENTORY,"sched_setaffinity",p.allowed?"":"not in the set of processors of this process");
        aios_graph_number(g,cpu,"cpu.id",p.id,"","cpu/online",AIOS_SCOPE_BOOT);
        aios_graph_number(g,cpu,"cpu.usable",p.allowed,"","Cpus_allowed_list",AIOS_SCOPE_PROCESS);
        if(p.node<i.nodes)aios_graph_relate(g,AIOS_RELATION_LOCAL,cpu,node[p.node],0);
        caches(s,m,p.id,package);
    }
    (void)aios_topology_destroy(t);
}

/* --- PCI ------------------------------------------------------------------------------------------- */
/* "8.0 GT/s PCIe" in thousands of transfers of a lane per second and million. */
static int speed(const char *text,uint64_t *out) {
    char *end;const unsigned long whole=strtoul(text,&end,10);unsigned long part=0;
    if(end==text || whole>1000)return -1;
    if(*end=='.' && end[1]>='0' && end[1]<='9'){part=(unsigned long)(end[1]-'0');end+=2;}
    if(strncmp(end," GT/s",5))return -1;
    *out=whole*1000+part*100;return 0;
}
static void link_facts(scan *s,uint32_t node,const char *bdf) {
    static const struct {const char *fact,*file;int width;uint32_t scope;} what[]={
        {"pci.link_speed_maximum","max_link_speed",0,AIOS_SCOPE_HARDWARE},{"pci.link_width_maximum","max_link_width",1,AIOS_SCOPE_HARDWARE},
        {"pci.link_speed","current_link_speed",0,AIOS_SCOPE_MOMENT},{"pci.link_width","current_link_width",1,AIOS_SCOPE_MOMENT}};
    for(size_t i=0;i<sizeof(what)/sizeof(what[0]);i++) {
        uint64_t v=0;
        const file_state f=scan_read(s,"sys","bus/pci/devices/%s/%s",bdf,what[i].file);
        if(f==FILE_ABSENT && !i){aios_graph_missing(s->g,node,what[i].fact,AIOS_FACT_UNAVAILABLE,what[i].file,what[i].scope,"the function has no PCI Express link of its own");return;}
        const int good=f==FILE_GOT && (what[i].width?scan_whole(s->text,&v)==0 && v && v<=64:speed(s->text,&v)==0);
        if(good)aios_graph_number(s->g,node,what[i].fact,v,what[i].width?"lanes":"million transfers per second and lane",what[i].file,what[i].scope);
        else aios_graph_missing(s->g,node,what[i].fact,scan_state(f),what[i].file,what[i].scope,f==FILE_GOT?"the system says that it does not know":scan_reason(f));
    }
}
static int link_name(scan *s,const char *name,char *out,size_t room) {
    char path[SCAN_PATH],to[SCAN_PATH];
    errno=ENAMETOOLONG;
    if(scan_path(s,path,sizeof(path),"sys",name)!=0)return -1;
    const ssize_t n=readlink(path,to,sizeof(to)-1);
    if(n<=0)return -1;                /* errno: ENOENT if there is none */
    to[n]=0;
    const char *last=strrchr(to,'/');
    return (size_t)snprintf(out,room,"%s",last?last+1:to)<room?0:-1;
}
static void function_facts(scan *s,uint32_t node,const char *bdf) {
    aios_inventory *g=s->g;char name[SCAN_PATH/2],other[64];uint64_t v;
#define NUMBER(fact,file) scan_number(s,node,fact,"",file,AIOS_SCOPE_HARDWARE,"bus/pci/devices/%s/%s",bdf,file)
    NUMBER("pci.vendor","vendor");NUMBER("pci.device","device");NUMBER("pci.class","class");
#undef NUMBER
    if(scan_read(s,"sys","bus/pci/devices/%s/revision",bdf)==FILE_GOT && scan_whole(s->text,&v)==0)aios_graph_number(g,node,"pci.revision",v,"","revision",AIOS_SCOPE_HARDWARE);
    (void)snprintf(name,sizeof(name),"bus/pci/devices/%s/driver",bdf);
    if(link_name(s,name,other,sizeof(other))==0)aios_graph_text(g,node,"pci.driver",other,"driver",AIOS_SCOPE_BOOT);
    else if(errno==ENOENT)aios_graph_missing(g,node,"pci.driver",AIOS_FACT_UNAVAILABLE,"driver",AIOS_SCOPE_BOOT,"no driver is bound to it");
    else aios_graph_missing(g,node,"pci.driver",AIOS_FACT_DENIED,"driver",AIOS_SCOPE_BOOT,"the link to it could not be read");
    const file_state f=scan_read(s,"sys","bus/pci/devices/%s/numa_node",bdf);
    if(f==FILE_GOT && scan_whole(s->text,&v)==0) {
        char key[32];uint32_t to;
        (void)snprintf(key,sizeof(key),"node%u",(unsigned)v);
        aios_graph_number(g,node,"pci.memory_node",v,"","numa_node",AIOS_SCOPE_BOOT);
        if(aios_inventory_find(g,AIOS_UNIT_MEMORY_NODE,key,&to)==AIOS_OK)aios_graph_relate(g,AIOS_RELATION_LOCAL,node,to,0);
    } else aios_graph_missing(g,node,"pci.memory_node",f==FILE_GOT?AIOS_FACT_UNAVAILABLE:scan_state(f),"numa_node",AIOS_SCOPE_BOOT,f==FILE_GOT?"the firmware names no memory node for it":scan_reason(f));
    if(scan_read(s,"sys","bus/pci/devices/%s/boot_vga",bdf)==FILE_GOT && scan_whole(s->text,&v)==0)aios_graph_number(g,node,"pci.boot_vga",v,"","boot_vga",AIOS_SCOPE_BOOT);
    static const char *const errors[2][3]={{"pci.errors_fatal","aer_dev_fatal","TOTAL_ERR_FATAL"},{"pci.errors_nonfatal","aer_dev_nonfatal","TOTAL_ERR_NONFATAL"}};
    for(int i=0;i<2;i++) {
        const file_state e=scan_read(s,"sys","bus/pci/devices/%s/%s",bdf,errors[i][1]);
        if(e==FILE_GOT && aios_linux_parse_key(s->text,errors[i][2],&v)==0)aios_graph_number(g,node,errors[i][0],v,"errors since the start",errors[i][1],AIOS_SCOPE_MOMENT);
        else if(e==FILE_DENIED)aios_graph_missing(g,node,errors[i][0],AIOS_FACT_DENIED,errors[i][1],AIOS_SCOPE_MOMENT,scan_reason(e));
    }
    link_facts(s,node,bdf);
}
typedef struct {char path[SCAN_PATH/2],address[16];} found;
static int by_path(const void *a,const void *b){return strcmp(((const found*)a)->path,((const found*)b)->path);}
static uint32_t place_of(const scan *s,const char *bdf) {
    for(uint32_t i=0;i<s->pci_count;i++)if(!strcmp(s->pci[i].address,bdf))return s->pci[i].node;
    return NONE;
}
static void pci(scan *s) {
    aios_inventory *g=s->g;char path[SCAN_PATH];
    (void)scan_path(s,path,sizeof(path),"sys","bus/pci/devices");
    listing l=scan_list(s,path);
    if(l.state==FILE_ABSENT || l.state==FILE_DENIED || l.state==FILE_FAILED)
        aios_graph_missing(g,0,"pci.functions",scan_state(l.state),"bus/pci/devices",AIOS_SCOPE_BOOT,l.state==FILE_ABSENT?"the system shows no PCI bus":scan_reason(l.state));
    found *f=calloc(l.count?l.count:1,sizeof(*f));
    s->pci=calloc(l.count?l.count:1,sizeof(*s->pci));
    s->pci_bytes=l.count*sizeof(*s->pci);
    if(!f || !s->pci){s->pci_bytes=0;aios_graph_cut(g);free(f);scan_release(s,&l);return;}
    aios_graph_work(g,l.count*sizeof(*f)+s->pci_bytes,0);
    uint32_t n=0;
    for(uint32_t i=0;i<l.count;i++) {
        const char *bdf=scan_name(&l,i);char name[SCAN_PATH/2];
        if(!scan_pci_address(bdf))continue;
        (void)snprintf(name,sizeof(name),"bus/pci/devices/%s",bdf);
        if(scan_resolve(s,name,f[n].path,sizeof(f[n].path))!=0)f[n].path[0]=0;       /* gone, or no link */
        (void)snprintf(f[n++].address,sizeof(f[0].address),"%s",bdf);
    }
    qsort(f,n,sizeof(*f),by_path);         /* a container is a part of the path, so it comes first */
    uint32_t done=0;
    for(uint32_t i=0;i<n && !scan_late(s);i++) {
        char *save,copy[SCAN_PATH/2];uint32_t in=0;int known=0;
        (void)snprintf(copy,sizeof(copy),"%s",f[i].path);
        for(char *part=strtok_r(copy,"/",&save);part;part=strtok_r(NULL,"/",&save)) {
            if(!strncmp(part,"pci",3) && isxdigit((unsigned char)part[3]) && strchr(part,':')) {
                in=aios_graph_node(g,AIOS_UNIT_PCI_ROOT,0,part,"");known=1;
                aios_graph_address(g,in,AIOS_ADDRESS_INVENTORY,"bus/pci/devices","");
            } else if(scan_pci_address(part) && strcmp(part,f[i].address)) {
                const uint32_t up=place_of(s,part);
                if(up!=NONE)in=up;
            }
        }
        const uint32_t node=aios_graph_node(g,AIOS_UNIT_PCI_FUNCTION,in==NONE?0:in,f[i].address,"");
        if(node==NONE)break;
        if(!known)aios_graph_missing(g,node,"pci.path",AIOS_FACT_UNAVAILABLE,"bus/pci/devices",AIOS_SCOPE_BOOT,"the system does not show where it is attached");
        aios_graph_address(g,node,AIOS_ADDRESS_INVENTORY,"bus/pci/devices","a driver decides what can be done with it");
        memcpy(s->pci[s->pci_count].address,f[i].address,sizeof(f[i].address));
        s->pci[s->pci_count++].node=node;done++;
        function_facts(s,node,f[i].address);
    }
    if(done<n)aios_graph_cut(g);
    /* Functions of one device, and virtual ones with theirs. */
    for(uint32_t i=0;i<s->pci_count;i++) {
        char name[96],other[64],first[16];
        memcpy(first,s->pci[i].address,sizeof(first));first[strlen(first)-1]='0';
        if(strcmp(first,s->pci[i].address))aios_graph_relate(g,AIOS_RELATION_FUNCTION,s->pci[i].node,place_of(s,first),0);
        (void)snprintf(name,sizeof(name),"bus/pci/devices/%s/physfn",s->pci[i].address);
        if(link_name(s,name,other,sizeof(other))==0) {
            aios_graph_number(g,s->pci[i].node,"pci.virtual_function",1,"","physfn",AIOS_SCOPE_BOOT);
            aios_graph_relate(g,AIOS_RELATION_VIRTUAL,s->pci[i].node,place_of(s,other),0);
        }
    }
    if(l.state==FILE_GOT)aios_graph_derived(g,0,"pci.functions",s->pci_count,"functions","bus/pci/devices",AIOS_SCOPE_BOOT,"those that are visible here");
    aios_graph_work(g,0,l.count*sizeof(*f));free(f);
    scan_release(s,&l);
}

/* --- one scan, and the whole --------------------------------------------------------------------------- */
/* What may come and go while it is read. */
static uint64_t devices(scan *s) {
    static const char *const where[]={"bus/pci/devices","class/drm","class/accel"};
    uint64_t h=UINT64_C(14695981039346656037);char path[SCAN_PATH];
    for(int i=0;i<3;i++) {
        (void)scan_path(s,path,sizeof(path),"sys",where[i]);
        listing l=scan_list(s,path);
        for(uint32_t k=0;k<l.count;k++)for(const char *c=scan_name(&l,k);;c++){h=(h^(unsigned char)*c)*UINT64_C(1099511628211);if(!*c)break;}
        scan_release(s,&l);
    }
    return h;
}
static void none(uint32_t *at,size_t n){for(size_t i=0;i<n;i++)at[i]=NONE;}
int aios_inventory_create(const aios_inventory_config *c,aios_inventory **out) {
    static const aios_inventory_config usual={0};
    if(out)*out=NULL;
    if(!c)c=&usual;
    aios_inventory_limits limits;
    if(!out || aios_graph_limits(&c->limits,&limits)!=0 || (c->root && !*c->root))return AIOS_INVALID;
    if(limits.arena_bytes<sizeof(scan))return AIOS_NOMEM;
    scan *s=malloc(sizeof(*s));
    if(!s)return AIOS_NOMEM;
    const uint64_t began=now();
    for(uint32_t restarts=0;;restarts++) {
        memset(s,0,sizeof(*s));
        s->root=c->root;s->began=began;
        none(s->processor,AIOS_TOPOLOGY_PROCESSORS);none(&s->cache[0][0],(size_t)SCAN_CACHES*AIOS_TOPOLOGY_PROCESSORS);
        aios_inventory *g=s->g=aios_graph_open(&limits);
        if(!g){free(s);return AIOS_NOMEM;}
        aios_graph_work(g,sizeof(*s),0);
        g->info.recorded=c->root!=NULL;g->info.restarts=restarts;
        char path[SCAN_PATH],real[PATH_MAX];
        if(scan_path(s,path,sizeof(path),"sys",".")==0 && realpath(path,real))(void)snprintf(s->base,sizeof(s->base),"%.*s",(int)sizeof(s->base)-1,real);
        static const struct {const char *name;uint32_t cut;void (*read)(scan *);} part[]={
            {"machine",AIOS_INVENTORY_CUT_PROCESSORS,machine},{"processors",AIOS_INVENTORY_CUT_PROCESSORS,processors},
            {"pci",AIOS_INVENTORY_CUT_PCI,pci},{"graphics",AIOS_INVENTORY_CUT_GRAPHICS,scan_graphics}};
        const uint64_t before=devices(s);
        for(size_t i=0;i<sizeof(part)/sizeof(part[0]);i++) {
            g->part=part[i].cut;
            if(g->info.nodes || !i){if(i && scan_late(s))continue;part[i].read(s);}
            if(c->after)c->after(c->user,part[i].name);
        }
        const int moved=devices(s)!=before;
        aios_graph_work(g,0,s->pci_bytes);free(s->pci);
        if(s->answer){aios_graph_work(g,0,limits.response_bytes);free(s->answer);}
        aios_graph_work(g,0,sizeof(*s));
        if(!g->info.nodes){(void)aios_inventory_destroy(g);free(s);return AIOS_NOMEM;}
        if(moved && restarts<limits.retries && now()-began<limits.deadline_ns){(void)aios_inventory_destroy(g);continue;}
        g->info.changing=(uint32_t)moved;
        free(s);
        const int rc=aios_graph_close(g);
        g->info.elapsed_ns=now()-began;
        if(rc!=0){(void)aios_inventory_destroy(g);return AIOS_OVERFLOW;}
        *out=g;return AIOS_OK;
    }
}
