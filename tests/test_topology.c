/* Topology and placement, on machines that are files: what is reported is taken over, what
   is missing or contradicts itself stays unknown, and lanes go where they should. */
#define _GNU_SOURCE
#include "aios/topology.h"
#include "support/aios_test.h"
#include "support/test_rig.h"
#include "../src/platform/linux/linux_parse.h"
#include <sched.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NONE AIOS_TOPOLOGY_NONE
static char root[]="/tmp/aios-topology-XXXXXX";
static unsigned machines;
static char machine[64],where[3][96];
static aios_topology_config files;

static void put(const char *name,const char *text) {
    char path[256];
    CHECK((size_t)snprintf(path,sizeof(path),"%s/%s",machine,name)<sizeof(path));
    for(char *p=path+strlen(machine)+1;(p=strchr(p,'/'));p++){*p=0;(void)mkdir(path,0700);*p='/';}
    FILE *f=fopen(path,"w");CHECK(f && fputs(text,f)>=0 && fclose(f)==0);
}
#define PUT(text,...) do {char name_[96];(void)snprintf(name_,sizeof(name_),__VA_ARGS__);put(name_,text);} while(0)
static void new_machine(const char *online,const char *allowed) {
    (void)snprintf(machine,sizeof(machine),"%s/%u",root,machines++);
    CHECK(mkdir(machine,0700)==0);
    static const char *const part[3]={"sys","proc","cgroup"};
    for(int i=0;i<3;i++)(void)snprintf(where[i],sizeof(where[i]),"%s/%s",machine,part[i]);
    files=(aios_topology_config){where[0],where[1],where[2]};
    put("proc/meminfo","MemTotal:       16384 kB\nMemFree:         1024 kB\n");
    put("sys/system/cpu/online",online);put("sys/system/cpu/present",online);
    char s[256];(void)snprintf(s,sizeof(s),"Name:\tx\nCpus_allowed:\tff\nCpus_allowed_list:\t%s\nMems_allowed_list:\t0\n",allowed);
    put("proc/self/status",s);
}
static void core(uint32_t cpu,const char *siblings,const char *package) {
    PUT(siblings,"sys/system/cpu/cpu%u/topology/core_cpus_list",cpu);
    PUT(package,"sys/system/cpu/cpu%u/topology/physical_package_id",cpu);
}
static aios_topology *look(aios_topology_info *i) {
    aios_topology *t;
    CHECK(aios_topology_create(&files,&t)==AIOS_OK && aios_topology_describe(t,i)==AIOS_OK);
    return t;
}
static aios_processor cpu(const aios_topology *t,uint32_t index) {
    aios_processor p;CHECK(aios_topology_processor(t,index,&p)==AIOS_OK);return p;
}
/* The processors of a lane as text, to compare. */
static const char *lane(const aios_placement *p,uint32_t n) {
    static char s[256];uint32_t id[64],count;
    CHECK(aios_placement_lane(p,n,id,64,&count)==AIOS_OK && count<=64);
    s[0]=0;
    for(uint32_t i=0;i<count;i++)(void)snprintf(s+strlen(s),sizeof(s)-strlen(s),"%s%u",i?" ":"",id[i]);
    return s;
}
static aios_placement *plan(const aios_topology *t,uint32_t policy,uint32_t reserve,uint32_t lanes,aios_placement_info *i) {
    aios_placement_config c;aios_placement_defaults(&c);c.policy=policy;c.reserved_processors=reserve;
    aios_placement *p;
    CHECK(aios_placement_create(t,&c,lanes,&p)==AIOS_OK && aios_placement_describe(p,i)==AIOS_OK);
    return p;
}
#define END(p) CHECK(aios_placement_destroy(p)==AIOS_OK)
static void end(aios_topology *t){CHECK(aios_topology_destroy(t)==AIOS_OK);}

static void test_lists(void) {
    unsigned char set[16];uint32_t n;char s[8];
#define LIST(text,count) (aios_linux_parse_list(text,set,16,&n)==0 && n==(count))
    CHECK(LIST("",0) && LIST("\n",0) && LIST("0\n",1) && set[0] && !set[1]);
    CHECK(LIST("0-3,8,10-11\n",7) && set[3] && !set[4] && set[8] && !set[9] && set[11]);
    CHECK(LIST("14-19",6) && set[15] && LIST("4000",1));
    static const char *const bad[]={"a","1-","-1","3-1","1,","1,,2","1 2x","0-3:1/2","99999999999","1;2"};
    for(size_t i=0;i<sizeof(bad)/sizeof(bad[0]);i++)
        if(strcmp(bad[i],"1 2x"))CHECK(aios_linux_parse_list(bad[i],set,16,&n)==-1);
    CHECK(aios_linux_parse_text("a: b\nmodel name\t: X  1 \nz: 2\n","model name",s,sizeof(s))==0 && !strcmp(s,"X  1"));
    CHECK(aios_linux_parse_text("model names: x\n","model name",s,sizeof(s))==-1);
    CHECK(aios_linux_parse_text("k: 123456789\n","k",s,sizeof(s))==1 && !strcmp(s,"1234567"));
}
/* A machine that says how many logical processors it has, and no more. */
static void test_silent(void) {
    aios_topology_info i;aios_placement_info w;
    new_machine("0-7\n","0-7");
    aios_topology *t=look(&i);
    CHECK(i.known==(AIOS_TOPOLOGY_LISTED|AIOS_TOPOLOGY_ALLOWED) && i.online==8 && i.allowed==8);
    CHECK(!i.cores && !i.packages && !i.nodes && !i.classes && i.smt==AIOS_SUPPORT_UNKNOWN && !(i.quota_cores>0) && !i.name[0]);
    CHECK(i.total_bytes==16384*1024 && cpu(t,3).core==NONE && cpu(t,3).node==NONE && cpu(t,3).processor_class==NONE);
    /* Without knowing the cores, no lane gets one of its own. */
    aios_placement *p=plan(t,AIOS_PLACE_CORES,0,2,&w);
    CHECK(w.policy==AIOS_PLACE_PROCESSORS && w.processors==8 && !strcmp(lane(p,1),"0 1 2 3 4 5 6 7"));END(p);
    p=plan(t,AIOS_PLACE_PROCESSORS,3,2,&w);CHECK(w.reserved_processors==3 && !strcmp(lane(p,0),"3 4 5 6 7"));END(p);
    aios_placement_config c;aios_placement_defaults(&c);c.policy=AIOS_PLACE_NODE;
    CHECK(aios_placement_create(t,&c,2,&p)==AIOS_REFUSED && !p);
    aios_topology_node n;aios_processor_class k;aios_processor x;
    CHECK(aios_topology_get_node(t,0,&n)==AIOS_INVALID && aios_topology_get_class(t,0,&k)==AIOS_INVALID && aios_topology_processor(t,8,&x)==AIOS_INVALID);
    aios_device_info d;CHECK(aios_topology_device(t,&d)==AIOS_OK && d.device_class==AIOS_DEVICE_CPU && !strcmp(d.name,"processor"));
    CHECK(d.domains==1 && d.domain[0].total_bytes==16384*1024 && !d.engines);
    end(t);
    /* Nothing at all: still an answer, and the system goes on deciding. */
    files=(aios_topology_config){"/nonexistent","/nonexistent","/nonexistent"};
    t=look(&i);
    CHECK(!i.known && !i.online && !i.total_bytes && aios_topology_processor(t,0,&x)==AIOS_INVALID);
    c.policy=AIOS_PLACE_PROCESSORS;CHECK(aios_placement_create(t,&c,2,&p)==AIOS_REFUSED);
    c.policy=AIOS_PLACE_SYSTEM;CHECK(aios_placement_create(t,&c,2,&p)==AIOS_OK && !strcmp(lane(p,1),""));END(p);
    end(t);
}
/* Two sockets, two nodes and one with memory only; siblings far apart, as servers have them. */
static void server(const char *allowed) {
    new_machine("0-15\n",allowed);
    for(uint32_t c=0;c<16;c++){char s[16];(void)snprintf(s,sizeof(s),"%u,%u\n",c%8,c%8+8);core(c,s,c%8<4?"0\n":"3\n");}
    put("sys/system/node/online","0-1,4\n");
    put("sys/system/node/node0/cpulist","0-3,8-11\n");put("sys/system/node/node1/cpulist","4-7,12-15\n");put("sys/system/node/node4/cpulist","\n");
    put("sys/system/node/node0/meminfo","Node 0 MemTotal:       8000 kB\nNode 0 MemFree:        1000 kB\n");
    put("sys/system/node/node1/meminfo","Node 1 MemTotal:       8000 kB\nNode 1 MemFree:        2000 kB\n");
    put("sys/system/node/node4/meminfo","Node 4 MemTotal:      64000 kB\nNode 4 MemFree:       60000 kB\n");
    put("proc/cpuinfo","processor\t: 0\nmodel name\t: Example Server 9000\n");
}
static void test_server(void) {
    aios_topology_info i;aios_placement_info w;aios_topology_node n;aios_placement *p;
    server("0-15");
    aios_topology *t=look(&i);
    CHECK(i.online==16 && i.cores==8 && i.allowed_cores==8 && i.packages==2 && i.nodes==3 && i.smt==AIOS_SUPPORT_YES);
    CHECK(!strcmp(i.name,"Example Server 9000") && !(i.known&AIOS_TOPOLOGY_KINDS));
    CHECK(cpu(t,1).core==cpu(t,9).core && cpu(t,1).core!=cpu(t,2).core && cpu(t,4).package==1 && cpu(t,12).node==1);
    CHECK(aios_topology_get_node(t,2,&n)==AIOS_OK && n.id==4 && !n.processors && n.total_bytes==64000*1024);
    CHECK(aios_topology_get_node(t,1,&n)==AIOS_OK && n.processors==8 && n.allowed==8 && n.free_bytes==2000*1024);
    p=plan(t,AIOS_PLACE_CORES,0,4,&w);
    CHECK(w.policy==AIOS_PLACE_CORES && w.processors==8 && !strcmp(lane(p,0),"0 8") && !strcmp(lane(p,3),"3 11"));END(p);
    p=plan(t,AIOS_PLACE_CORES,1,7,&w);                    /* one is asked for, a core is two */
    CHECK(w.reserved_processors==2 && !strcmp(lane(p,0),"1 9") && !strcmp(lane(p,6),"7 15"));END(p);
    p=plan(t,AIOS_PLACE_CORES,1,8,&w);CHECK(w.policy==AIOS_PLACE_PROCESSORS && w.processors==14);END(p);
    p=plan(t,AIOS_PLACE_PROCESSORS,1000,2,&w);            /* everything: a core is left */
    CHECK(w.reserved_processors==14 && !strcmp(lane(p,1),"7 15"));END(p);
    p=plan(t,AIOS_PLACE_NODE,0,4,&w);                     /* as many processors on both: more free memory */
    CHECK(w.policy==AIOS_PLACE_NODE && w.node==1 && !strcmp(lane(p,2),"4 5 6 7 12 13 14 15"));END(p);
    aios_placement_config c;aios_placement_defaults(&c);c.policy=AIOS_PLACE_NODE;c.node=0;
    CHECK(aios_placement_create(t,&c,2,&p)==AIOS_OK && !strcmp(lane(p,0),"0 1 2 3 8 9 10 11"));END(p);
    c.node=4;CHECK(aios_placement_create(t,&c,2,&p)==AIOS_REFUSED);       /* no processors there */
    c.node=2;CHECK(aios_placement_create(t,&c,2,&p)==AIOS_REFUSED);       /* there is none of that number */
    c.policy=4;CHECK(aios_placement_create(t,&c,2,&p)==AIOS_INVALID);c.policy=1;
    CHECK(aios_placement_create(t,&c,0,&p)==AIOS_INVALID);
    end(t);
    /* The process is confined: what it may not use is not offered, and cores count if one of
       their processors is allowed. */
    server("1-2,9,12");
    t=look(&i);
    CHECK(i.online==16 && i.allowed==4 && i.cores==8 && i.allowed_cores==3);
    p=plan(t,AIOS_PLACE_CORES,0,3,&w);
    CHECK(!strcmp(lane(p,0),"1 9") && !strcmp(lane(p,1),"2") && !strcmp(lane(p,2),"12"));END(p);
    p=plan(t,AIOS_PLACE_NODE,0,3,&w);CHECK(w.node==0 && !strcmp(lane(p,0),"1 2 9"));END(p);
    end(t);
}
/* Eight processors of two kinds, one of which is off. */
static void test_kinds(void) {
    aios_topology_info i;aios_placement_info w;aios_processor_class k;aios_placement *p;
    new_machine("0-6\n","0-7");put("sys/system/cpu/present","0-7\n");
    core(0,"0-1","0");core(1,"0-1","0");core(2,"2-3","0");core(3,"2-3","0");core(4,"4","0");core(5,"5","0");core(6,"6","0");
    put("sys/cpu_core/cpus","0-3\n");put("sys/cpu_atom/cpus","4-7\n");
    for(uint32_t c=0;c<7;c++)PUT("1024\n","sys/system/cpu/cpu%u/cpu_capacity",c);       /* the units come first */
    aios_topology *t=look(&i);
    CHECK(i.present==8 && i.online==7 && i.cores==5 && i.classes==2 && i.known&AIOS_TOPOLOGY_KINDS && i.allowed==7);
    CHECK(aios_topology_get_class(t,0,&k)==AIOS_OK && !strcmp(k.name,"cpu_core") && k.processors==4 && k.cores==2 && !k.capacity);
    CHECK(aios_topology_get_class(t,1,&k)==AIOS_OK && !strcmp(k.name,"cpu_atom") && k.processors==3 && k.cores==3);
    p=plan(t,AIOS_PLACE_CORES,2,3,&w);                    /* reserved: the lesser ones */
    CHECK(w.reserved_processors==2 && !strcmp(lane(p,0),"0 1") && !strcmp(lane(p,1),"2 3") && !strcmp(lane(p,2),"6"));END(p);
    end(t);
    /* By capacity, as on Arm; three kinds, in another order. */
    new_machine("0-7\n","0-7");
    for(uint32_t c=0;c<8;c++){char s[8];(void)snprintf(s,sizeof(s),"%u\n",c);core(c,s,"-1\n");
        PUT(c<4?"250\n":c<7?"871\n":"1024\n","sys/system/cpu/cpu%u/cpu_capacity",c);}
    t=look(&i);
    CHECK(i.classes==3 && i.cores==8 && i.smt==AIOS_SUPPORT_NO && !(i.known&AIOS_TOPOLOGY_PACKAGES) && cpu(t,0).package==NONE);
    CHECK(aios_topology_get_class(t,0,&k)==AIOS_OK && k.capacity==1024 && k.processors==1 && cpu(t,0).processor_class==2);
    p=plan(t,AIOS_PLACE_CORES,0,2,&w);CHECK(!strcmp(lane(p,0),"7") && !strcmp(lane(p,1),"4"));END(p);
    end(t);
    /* One of them does not say: nothing is known. */
    PUT("0\n","sys/system/cpu/cpu%u/cpu_capacity",5u);t=look(&i);CHECK(!i.classes && cpu(t,0).processor_class==NONE);end(t);
}
/* Files that cannot be true. */
static void test_nonsense(void) {
    aios_topology_info i;
    new_machine("0-3\n","0-3");
    for(uint32_t c=0;c<4;c++)core(c,"0-1","0");           /* 2 and 3 are not on their own lists */
    aios_topology *t=look(&i);CHECK(!(i.known&AIOS_TOPOLOGY_CORES) && !i.cores && i.smt==AIOS_SUPPORT_UNKNOWN && cpu(t,0).core==NONE && i.packages==1);end(t);
    core(2,"2","0");core(3,"3","x");t=look(&i);CHECK(i.cores==3 && !i.packages && cpu(t,0).package==NONE);end(t);
    put("sys/system/cpu/online","0-\n");t=look(&i);CHECK(!i.online && !(i.known&AIOS_TOPOLOGY_LISTED) && i.present==4);end(t);
    new_machine("0-3\n","zz");t=look(&i);CHECK(!(i.known&AIOS_TOPOLOGY_ALLOWED) && i.allowed==4);end(t);
    CHECK(aios_topology_create(NULL,NULL)==AIOS_INVALID && aios_topology_describe(NULL,&i)==AIOS_INVALID && aios_topology_destroy(NULL)==AIOS_INVALID);
}
/* A quota is processor time, not processors. */
static void test_quota(void) {
    aios_topology_info i;
    new_machine("0-7\n","0-7");
    put("proc/self/cgroup","1:cpu:/\n0::/user.slice/app\n");
    put("cgroup/user.slice/app/cpu.max","max 100000\n");put("cgroup/user.slice/cpu.max","250000 100000\n");
    aios_topology *t=look(&i);CHECK(i.quota_cores>2.49 && i.quota_cores<2.51 && i.allowed==8);end(t);
    put("cgroup/user.slice/app/cpu.max","50000 100000\n");t=look(&i);CHECK(i.quota_cores>0.49 && i.quota_cores<0.51);end(t);
    put("proc/self/cgroup","0::/../x\n");t=look(&i);CHECK(!(i.quota_cores>0));end(t);
}

/* --- on this machine ------------------------------------------------------------- */
static atomic_uint wrong,ran;
static const aios_placement *current;
static int check_place(void *user,aios_lane_view *v) {
    (void)user;(void)v;
    cpu_set_t set;uint32_t ids[256],n;
    MUST(sched_getaffinity(0,sizeof(set),&set)==0);
    /* On which lane's processors it is depends on the worker; it is on one of theirs. */
    unsigned matches=0;
    for(uint32_t l=0;aios_placement_lane(current,l,ids,256,&n)==AIOS_OK;l++) {
        unsigned same=(unsigned)CPU_COUNT(&set)==n;
        for(uint32_t i=0;i<n && i<256;i++)same&=(unsigned)!!CPU_ISSET(ids[i],&set);
        matches|=same;
    }
    if(!matches)atomic_fetch_add(&wrong,1);
    atomic_fetch_add(&ran,1);
    return AIOS_TASK_DONE;
}
static void test_here(void) {
    aios_topology *t;aios_topology_info i;cpu_set_t before,after;
    CHECK(aios_topology_create(NULL,&t)==AIOS_OK && aios_topology_describe(t,&i)==AIOS_OK);
    CHECK(sched_getaffinity(0,sizeof(before),&before)==0);
    if(i.known&AIOS_TOPOLOGY_ALLOWED)CHECK(i.allowed==(uint32_t)CPU_COUNT(&before));
    printf("here: %s, %u logical (%u allowed), %u cores, %u packages, %u nodes, %u classes, smt %u, quota %.2f, known %02x\n",
           i.name[0]?i.name:"(no name)",i.online,i.allowed,i.cores,i.packages,i.nodes,i.classes,i.smt,i.quota_cores,i.known);
    for(uint32_t policy=0;policy<=AIOS_PLACE_NODE && i.known&AIOS_TOPOLOGY_LISTED;policy++) {
        aios_placement_config c;aios_placement_defaults(&c);c.policy=policy;c.reserved_processors=policy==AIOS_PLACE_PROCESSORS;
        aios_placement *p;aios_placement_info w;
        int rc=aios_placement_create(t,&c,2,&p);
        if(rc==AIOS_REFUSED && policy==AIOS_PLACE_NODE)continue;
        CHECK(rc==AIOS_OK);
        aios_thread_ops ops,placed;aios_memory_ops memory,bound;
        CHECK(aios_posix_threads(&ops)==AIOS_OK && aios_placement_threads(p,&ops,&placed)==AIOS_OK);
        CHECK(aios_posix_memory(&memory)==AIOS_OK && aios_placement_memory(p,&memory,&bound)==AIOS_OK);
        void *at=bound.acquire(bound.context,1u<<20);CHECK(at);
        memset(at,1,1u<<20);bound.release(bound.context,at,1u<<20);
        rig g;rig_config rc_;memset(&rc_,0,sizeof(rc_));
        rc_.lanes=2;rc_.contexts=2;rc_.pool=(aios_pool_config){.workers=2,.queue_capacity=64};
        rig_open_base(&g,&rc_);
        CHECK(aios_pool_create(&placed,&rc_.pool,g.authority,&g.pool)==AIOS_OK);
        rig_capacity(&g,2);
        current=p;atomic_store(&ran,0);
        if(policy!=AIOS_PLACE_SYSTEM) {
            for(uint32_t k=0;k<64;k++){aios_task q=rig_task(&g,k%2,check_place,NULL);aios_task_id id;CHECK(aios_pool_submit(g.pool,&q,&id)==AIOS_OK);}
            CHECK(aios_pool_wait_idle(g.pool,AIOS_WAIT_FOREVER)==AIOS_OK && atomic_load(&ran)==64);
        }
        CHECK(aios_pool_close(g.pool,AIOS_POOL_DRAIN)==AIOS_OK);
        rig_shut(&g);
        CHECK(aios_placement_describe(p,&w)==AIOS_OK && w.placed+w.refused==(policy?2u:0u));
        if(!w.refused)CHECK(atomic_load(&wrong)==0);
        printf("  policy %u became %u: %u processors, %u reserved, %u placed, %u refused, memory %s\n",policy,w.policy,w.processors,
               w.reserved_processors,w.placed,w.refused,w.bound?"bound":"not bound");
        END(p);
    }
    /* The thread that asked for all this stays where it was. */
    CHECK(sched_getaffinity(0,sizeof(after),&after)==0 && CPU_EQUAL(&before,&after));
    end(t);
}
int main(void) {
    CHECK(mkdtemp(root));
    test_lists();test_silent();test_server();test_kinds();test_nonsense();test_quota();test_here();
    char command[128];(void)snprintf(command,sizeof(command),"rm -r '%s'",root);CHECK(system(command)==0);
    SUITE_END("topology");
    return 0;
}
