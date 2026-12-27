/* The inventory, on machines that are files. What is reported is taken over with its
   source, what is missing says why, answers that make no sense add nothing, and no
   budget is exceeded. All of these machines are made up. */
#define _GNU_SOURCE
#include "aios/inventory.h"
#include "support/aios_test.h"
#include "../src/platform/common/inventory.h"
#include <dirent.h>
#include <errno.h>
#include <malloc.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char root[]="/tmp/aios-inventory-XXXXXX";
static unsigned machines;
static char machine[64];

/* --- machines ------------------------------------------------------------------------- */
static void above(char *path) {
    for(char *p=path+strlen(machine)+1;(p=strchr(p,'/'));p++){*p=0;(void)mkdir(path,0700);*p='/';}
}
static void put_bytes(const char *name,const void *b,size_t n) {
    char path[512];
    CHECK((size_t)snprintf(path,sizeof(path),"%s/%s",machine,name)<sizeof(path));
    above(path);
    FILE *f=fopen(path,"w");CHECK(f && fwrite(b,1,n,f)==n && fclose(f)==0);
}
static void put(const char *name,const char *text){put_bytes(name,text,strlen(text));}
#define PUT(text,...) do {char name_[400];(void)snprintf(name_,sizeof(name_),__VA_ARGS__);put(name_,text);} while(0)
static void point(const char *name,const char *to) {
    char path[512];(void)snprintf(path,sizeof(path),"%s/%s",machine,name);
    above(path);CHECK(symlink(to,path)==0);
}
static void new_machine(void) {
    (void)snprintf(machine,sizeof(machine),"%s/%u",root,machines++);
    CHECK(mkdir(machine,0700)==0);
    put("proc/sys/kernel/arch","x86_64\n");put("proc/sys/kernel/osrelease","6.99.0-test\n");
    put("proc/meminfo","MemTotal:       16384 kB\nMemFree:  1024 kB\nMemAvailable:       2048 kB\n");
    put("proc/cpuinfo","processor\t: 0\nmodel name\t: Example \"One\"\nflags\t\t: fpu sse2 avx2\n");
    put("proc/self/status","Cpus_allowed_list:\t0-255\n");put("proc/self/cgroup","0::/\n");
}
static void processors(const char *online) {
    put("sys/devices/system/cpu/possible","0-255\n");put("sys/devices/system/cpu/present",online);put("sys/devices/system/cpu/online",online);
}
static void core(unsigned cpu,const char *siblings,const char *package,const char *id) {
    PUT(siblings,"sys/devices/system/cpu/cpu%u/topology/core_cpus_list",cpu);
    PUT(package,"sys/devices/system/cpu/cpu%u/topology/physical_package_id",cpu);
    PUT(id,"sys/devices/system/cpu/cpu%u/topology/core_id",cpu);
}
static void cache(unsigned cpu,unsigned index,const char *level,const char *type,const char *size,const char *shared) {
#define FILE_OF(name,text) PUT(text,"sys/devices/system/cpu/cpu%u/cache/index%u/" name,cpu,index)
    FILE_OF("level",level);FILE_OF("type",type);FILE_OF("size",size);FILE_OF("shared_cpu_list",shared);
    FILE_OF("coherency_line_size","64\n");FILE_OF("ways_of_associativity","8\n");
}
/* path: below sys/devices, ends in the address */
static void function(const char *path,const char *vendor,const char *device,const char *class,const char *driver) {
    const char *bdf=strrchr(path,'/')+1;char name[400],to[400];
    PUT(vendor,"sys/devices/%s/vendor",path);PUT(device,"sys/devices/%s/device",path);PUT(class,"sys/devices/%s/class",path);PUT("-1\n","sys/devices/%s/numa_node",path);
    if(driver) {
        (void)snprintf(name,sizeof(name),"sys/devices/%s/driver",path);(void)snprintf(to,sizeof(to),"%s/sys/bus/pci/drivers/%s",machine,driver);
        point(name,to);
    }
    (void)snprintf(name,sizeof(name),"sys/bus/pci/devices/%s",bdf);(void)snprintf(to,sizeof(to),"../../../devices/%s",path);
    point(name,to);
}
/* An entry of a class of a device: sys/class/drm/card0 */
static void entry(const char *path,const char *class,const char *name,const char *driver) {
    char at[400],to[400];
    (void)snprintf(at,sizeof(at),"sys/devices/%s/%s/%s/device",path,class,name);point(at,"../..");
    (void)snprintf(at,sizeof(at),"sys/class/%s/%s",class,name);(void)snprintf(to,sizeof(to),"../../devices/%s/%s/%s",path,class,name);point(at,to);
    if(driver) {
        (void)snprintf(at,sizeof(at),"%s/sys/devices/%s/driver",machine,path);
        if(access(at,F_OK)!=0 && errno==ENOENT){char l[8];if(readlink(at,l,sizeof(l))<0){(void)snprintf(at,sizeof(at),"sys/devices/%s/driver",path);(void)snprintf(to,sizeof(to),"/nowhere/%s",driver);point(at,to);}}
    }
}
static void screen(const char *path,const char *card,const char *connector,const char *status,const char *enabled) {
    char at[400],to[400];
    PUT(status,"sys/devices/%s/drm/%s/%s-%s/status",path,card,card,connector);PUT(enabled,"sys/devices/%s/drm/%s/%s-%s/enabled",path,card,card,connector);
    PUT(!strcmp(status,"connected\n")?"2560x1600\n1920x1200\n":"","sys/devices/%s/drm/%s/%s-%s/modes",path,card,card,connector);
    (void)snprintf(at,sizeof(at),"sys/class/drm/%s-%s",card,connector);(void)snprintf(to,sizeof(to),"../../devices/%s/drm/%s/%s-%s",path,card,card,connector);point(at,to);
}
static size_t sparse(unsigned char *out) {
    FILE *f=fopen(AIOS_SOURCE_DIR "/tests/fixtures/inventory/i915-sparse.txt","r");char line[256];size_t n=0;
    CHECK(f);
    while(fgets(line,sizeof(line),f))
        if(line[0]!='#')for(char *p=line,*end;;p=end){const unsigned long v=strtoul(p,&end,16);if(end==p)break;out[n++]=(unsigned char)v;}
    (void)fclose(f);
    return n;
}
static void u16(unsigned char *at,unsigned v){at[0]=(unsigned char)v;at[1]=(unsigned char)(v>>8);}
static void u64(unsigned char *at,uint64_t v){for(int i=0;i<8;i++)at[i]=(unsigned char)(v>>(8*i));}
static size_t engines(unsigned char *b,const unsigned (*of)[2],unsigned n) {
    memset(b,0,16+56*n);b[0]=(unsigned char)n;
    for(unsigned i=0;i<n;i++){u16(b+16+56*i,of[i][0]);u16(b+18+56*i,of[i][1]);u64(b+32+56*i,i);}
    return 16+56*n;
}
static size_t regions(unsigned char *b,uint64_t own) {
    memset(b,0,16+2*88);b[0]=own?2:1;
    u64(b+16+8,UINT64_C(16)<<30);u64(b+16+24,UINT64_C(16)<<30);
    if(own){u16(b+104,1);u64(b+104+8,own);u64(b+104+24,own/2);}
    return 16+88u*b[0];
}
#define IGPU "pci0000:00/0000:00:02.0"
static void igpu(const char *access,const char *status,const char *enabled) {
    unsigned char b[512];
    static const unsigned of[][2]={{0,0},{1,0},{2,0},{2,1},{3,0}};
    function(IGPU,"0x8086\n","0x8a5a\n","0x030000\n","i915");PUT("1\n","sys/devices/%s/boot_vga",IGPU);
    entry(IGPU,"drm","card0",NULL);entry(IGPU,"drm","renderD128",NULL);
    screen(IGPU,"card0","eDP-1",status,enabled);screen(IGPU,"card0","DP-1","disconnected\n","disabled\n");
    PUT("No error state collected\n","sys/devices/%s/drm/card0/error",IGPU);
    put("query/renderD128/access",access);put("query/card0/access",access);
    size_t n=sparse(b);CHECK(n==71);put_bytes("query/renderD128/i915.topology",b,n);
    n=engines(b,of,5);put_bytes("query/renderD128/i915.engines",b,n);
    n=regions(b,0);put_bytes("query/renderD128/i915.memory",b,n);
}
static void board(unsigned bus,unsigned card,unsigned minor,const char *connector) {
    char path[128],name[32];
    (void)snprintf(path,sizeof(path),"pci0000:00/0000:00:01.%u",bus-1);
    function(path,"0x8086\n","0x1901\n","0x060400\n","pcieport");
    (void)snprintf(path,sizeof(path),"pci0000:00/0000:00:01.%u/0000:%02x:00.1",bus-1,bus);
    function(path,"0x1002\n","0xab38\n","0x040300\n","snd_hda_intel");
    path[strlen(path)-1]='0';
    function(path,"0x1002\n","0x73df\n","0x030000\n","amdgpu");
    PUT("16.0 GT/s PCIe\n","sys/devices/%s/max_link_speed",path);PUT("16\n","sys/devices/%s/max_link_width",path);
    PUT("2.5 GT/s PCIe\n","sys/devices/%s/current_link_speed",path);PUT("255\n","sys/devices/%s/current_link_width",path);
    PUT("12868124672\n","sys/devices/%s/mem_info_vram_total",path);
    (void)snprintf(name,sizeof(name),"card%u",card);entry(path,"drm",name,NULL);if(connector)screen(path,name,connector,"connected\n","disabled\n");
    PUT("granted","query/%s/access",name);
    (void)snprintf(name,sizeof(name),"renderD%u",minor);entry(path,"drm",name,NULL);
    PUT("granted","query/%s/access",name);
}

/* --- questions ----------------------------------------------------------------------------- */
static aios_inventory *look_with(aios_inventory_config c) {
    aios_inventory *g;c.root=machine;
    CHECK(aios_inventory_create(&c,&g)==AIOS_OK);return g;
}
static aios_inventory *look(void){return look_with((aios_inventory_config){0});}
static void end(aios_inventory *g){CHECK(aios_inventory_destroy(g)==AIOS_OK);}
static uint32_t node(const aios_inventory *g,uint32_t kind,const char *key) {
    uint32_t id;
    if(aios_inventory_find(g,kind,key,&id)!=AIOS_OK){fprintf(stderr,"no %s %s\n",aios_unit_name(kind),key);CHECK(0);}
    return id;
}
static uint32_t count(const aios_inventory *g,uint32_t kind){uint32_t n;CHECK(aios_inventory_list(g,kind,NULL,0,&n)==AIOS_OK);return n;}
static int is(const aios_inventory *g,uint32_t id,const char *name,uint64_t v) {
    aios_fact f;return aios_inventory_get(g,id,name,&f)==AIOS_OK && f.state<=AIOS_FACT_DERIVED && !f.text && f.value==v;
}
static int says(const aios_inventory *g,uint32_t id,const char *name,const char *v) {
    aios_fact f;return aios_inventory_get(g,id,name,&f)==AIOS_OK && f.state<=AIOS_FACT_DERIVED && f.text && !strcmp(f.text,v);
}
static int lacks(const aios_inventory *g,uint32_t id,const char *name,uint32_t state) {
    aios_fact f;return aios_inventory_get(g,id,name,&f)==AIOS_OK && f.state==state && f.reason[0];
}
static uint32_t relations(const aios_inventory *g,uint32_t id,uint32_t kind){uint32_t n;CHECK(aios_inventory_relations(g,id,kind,NULL,0,&n)==AIOS_OK);return n;}
static uint32_t parent(const aios_inventory *g,uint32_t id){aios_unit u;CHECK(aios_inventory_unit(g,id,&u)==AIOS_OK);return u.parent;}
static aios_inventory_info info(const aios_inventory *g){aios_inventory_info i;CHECK(aios_inventory_describe(g,&i)==AIOS_OK);return i;}
static char *json(const aios_inventory *g,uint32_t flags) {
    size_t n;CHECK(aios_inventory_json(g,flags,NULL,0,&n)==AIOS_NOMEM && n);
    char *t=malloc(n+1);size_t again;
    CHECK(t && aios_inventory_json(g,flags,t,n+1,&again)==AIOS_OK && again==n && strlen(t)==n);
    CHECK(aios_inventory_json(g,flags,t,n,&again)==AIOS_NOMEM && again==n && strlen(t)==n-1);
    CHECK(aios_inventory_json(g,flags,t,n+1,&again)==AIOS_OK);
    return t;
}

/* --- processors ------------------------------------------------------------------------------ */
static void test_processors(void) {
    /* Numbers with gaps, one core with two processors far apart and one with a single one,
       caches of different reach, and one list that contradicts itself. */
    new_machine();processors("1,6,9,200\n");
    put("proc/self/status","Cpus_allowed_list:\t1,9\n");put("proc/self/cgroup","0::/a/b\n");put("cgroup/a/cpu.max","150000 100000\n");
    core(1,"1,200\n","3\n","40\n");core(200,"1,200\n","3\n","40\n");core(6,"6\n","3\n","41\n");core(9,"9\n","7\n","40\n");
    cache(1,0,"1\n","Data\n","48K\n","1,200\n");cache(200,0,"1\n","Data\n","48K\n","1,200\n");
    cache(6,0,"1\n","Data\n","32K\n","6\n");cache(9,0,"1\n","Data\n","32K\n","6\n");
    cache(1,1,"3\n","Unified\n","4096K\n","1,6,200\n");cache(200,1,"3\n","Unified\n","4096K\n","1,6,200\n");cache(6,1,"3\n","Unified\n","4096K\n","1,6,200\n");
    cache(9,1,"3\n","Unified\n","x\n","9\n");
    cache(1,2,"4\n","Unified\n","128M\n","1,6,9,200\n");cache(9,2,"4\n","Unified\n","128M\n","1,6,9,200\n");
    cache(200,2,"4\n","Unified\n","128M\n","1,6,9,200\n");cache(6,2,"4\n","Unified\n","128M\n","1,6,9,200\n");
    aios_inventory *g=look();
    CHECK(count(g,AIOS_UNIT_PROCESSOR)==4 && count(g,AIOS_UNIT_CORE)==3 && count(g,AIOS_UNIT_PACKAGE)==2);
    CHECK(is(g,0,"cpu.maximum",256) && is(g,0,"cpu.present",4) && is(g,0,"cpu.online",4) && is(g,0,"cpu.allowed",2) && is(g,0,"cpu.quota",1500));
    CHECK(says(g,0,"cpu.online_set","1,6,9,200") && says(g,0,"cpu.model","Example \"One\"") && says(g,0,"cpu.isa","fpu sse2 avx2") && is(g,0,"machine.virtual",0));
    const uint32_t far=node(g,AIOS_UNIT_PROCESSOR,"cpu200"),one=node(g,AIOS_UNIT_PROCESSOR,"cpu1"),nine=node(g,AIOS_UNIT_PROCESSOR,"cpu9");
    CHECK(parent(g,far)==parent(g,one) && parent(g,far)==node(g,AIOS_UNIT_CORE,"cpu1") && parent(g,nine)!=parent(g,one));
    CHECK(is(g,parent(g,far),"core.id",40) && is(g,parent(g,nine),"core.id",40));      /* the same number in two packages */
    CHECK(count(g,AIOS_UNIT_CACHE)==6);
    const uint32_t l1=node(g,AIOS_UNIT_CACHE,"L1-data-cpu1"),l3=node(g,AIOS_UNIT_CACHE,"L3-unified-cpu1"),l4=node(g,AIOS_UNIT_CACHE,"L4-unified-cpu1");
    CHECK(relations(g,l1,AIOS_RELATION_SHARES)==2 && relations(g,l3,AIOS_RELATION_SHARES)==3 && relations(g,l4,AIOS_RELATION_SHARES)==4);
    CHECK(says(g,l3,"cache.shared_by","1,6,200") && is(g,l3,"cache.bytes",4<<20) && is(g,l4,"cache.bytes",128<<20) && is(g,l1,"cache.ways",8));
    CHECK(parent(g,l3)==node(g,AIOS_UNIT_PACKAGE,"package3") && parent(g,l4)==0);
    const uint32_t odd=node(g,AIOS_UNIT_CACHE,"L1-data-cpu9");
    CHECK(lacks(g,odd,"cache.sharing",AIOS_FACT_CONTRADICTORY) && relations(g,odd,AIOS_RELATION_SHARES)==1);
    CHECK(lacks(g,node(g,AIOS_UNIT_CACHE,"L3-unified-cpu9"),"cache.bytes",AIOS_FACT_UNAVAILABLE));
    aios_unit u;
    CHECK(aios_inventory_unit(g,one,&u)==AIOS_OK && u.address==AIOS_ADDRESS_AFFINITY && !strcmp(u.address_by,"sched_setaffinity"));
    CHECK(aios_inventory_unit(g,far,&u)==AIOS_OK && u.address==AIOS_ADDRESS_INVENTORY && u.restriction[0] && is(g,far,"cpu.usable",0));
    end(g);
    /* Nothing at all: one node, reasons, and no number that is made up. */
    new_machine();(void)snprintf(machine+strlen(machine),8,"/none");
    g=look();
    CHECK(info(g).nodes==1 && !info(g).truncated && lacks(g,0,"cpu.online",AIOS_FACT_UNAVAILABLE) && lacks(g,0,"pci.functions",AIOS_FACT_UNAVAILABLE) && lacks(g,0,"memory.bytes",AIOS_FACT_UNAVAILABLE));
    CHECK(lacks(g,0,"cpu.cores",AIOS_FACT_UNAVAILABLE) && is(g,0,"graphics.gpus",0) && lacks(g,0,"machine.architecture",AIOS_FACT_UNAVAILABLE) && lacks(g,0,"cpu.quota",AIOS_FACT_UNAVAILABLE));
    end(g);
    /* Numbers of processors without cores, a node of memory without processors. */
    new_machine();processors("0-1\n");
    put("sys/devices/system/node/online","0,2\n");put("sys/devices/system/node/node0/cpulist","0-1\n");put("sys/devices/system/node/node2/cpulist","\n");
    put("sys/devices/system/node/node0/meminfo","Node 0 MemTotal: 8 kB\n");put("sys/devices/system/node/node2/meminfo","Node 2 MemTotal: 64 kB\n");
    put("sys/devices/system/node/node0/distance","10 17\n");put("sys/devices/system/node/node2/distance","28\n");
    g=look();
    const uint32_t n0=node(g,AIOS_UNIT_MEMORY_NODE,"node0"),n2=node(g,AIOS_UNIT_MEMORY_NODE,"node2");aios_relation d[4];uint32_t n;
    CHECK(!count(g,AIOS_UNIT_CORE) && count(g,AIOS_UNIT_PROCESSOR)==2 && is(g,n2,"memory.processors",0) && lacks(g,0,"cache.levels",AIOS_FACT_UNAVAILABLE));
    CHECK(aios_inventory_relations(g,n0,AIOS_RELATION_DISTANCE,d,4,&n)==AIOS_OK && n==3 && d[1].from==n0 && d[1].to==n2 && d[1].value==17 && d[2].from==n2 && d[2].value==28);
    CHECK(lacks(g,n2,"memory.distance",AIOS_FACT_CONTRADICTORY));
    end(g);
    /* Two kinds of core. */
    new_machine();processors("0-2\n");core(0,"0-1\n","0\n","0\n");core(1,"0-1\n","0\n","0\n");core(2,"2\n","0\n","8\n");
    put("sys/devices/cpu_core/cpus","0-1\n");put("sys/devices/cpu_atom/cpus","2\n");
    g=look();
    CHECK(is(g,0,"cpu.classes",2) && relations(g,node(g,AIOS_UNIT_CORE_CLASS,"cpu_core"),AIOS_RELATION_CLASS)==1 && is(g,node(g,AIOS_UNIT_CORE_CLASS,"cpu_core"),"class.processors",2));
    end(g);
}

/* --- the made-up Intel device --------------------------------------------------------------------- */
static void test_sparse(void) {
    static const char *const per[][3]={{"0/0","0-9",""},{"0/2","0,2,4,6,8","1,3,5,7,9"},{"0/3","9","0-8"},{"2/1","4-7","0-3,8-9"},{"2/4","1-9","0"}};
    new_machine();processors("0\n");igpu("granted","connected\n","enabled\n");
    aios_inventory *g=look();
    const uint32_t gpu=node(g,AIOS_UNIT_GPU,"0000:00:02.0");
    CHECK(is(g,gpu,"slice.maximum",3) && is(g,gpu,"slice.count",2) && says(g,gpu,"slice.enabled","0,2") && says(g,gpu,"slice.disabled","1"));
    CHECK(is(g,gpu,"subslice.count",5) && is(g,gpu,"eu.count",29) && count(g,AIOS_UNIT_EU)==29 && count(g,AIOS_UNIT_SUBSLICE)==5 && count(g,AIOS_UNIT_SLICE)==2);
    CHECK(says(g,node(g,AIOS_UNIT_SLICE,"0"),"subslice.enabled","0,2-3") && says(g,node(g,AIOS_UNIT_SLICE,"2"),"subslice.disabled","0,2-3") && is(g,node(g,AIOS_UNIT_SLICE,"2"),"subslice.maximum",5));
    for(size_t i=0;i<5;i++) {
        const uint32_t s=node(g,AIOS_UNIT_SUBSLICE,per[i][0]);aios_fact f;
        CHECK(says(g,s,"eu.enabled",per[i][1]) && aios_inventory_get(g,s,"eu.disabled",&f)==AIOS_OK && !strcmp(f.text,per[i][2]) && is(g,s,"eu.maximum",10));
    }
    /* Every unit by its own three numbers, from the file that was written by hand. */
    FILE *f=fopen(AIOS_SOURCE_DIR "/tests/fixtures/inventory/i915-sparse.expected","r");char want[32];uint32_t ids[64],n,at=0;
    CHECK(f && aios_inventory_inside(g,gpu,AIOS_UNIT_EU,ids,64,&n)==AIOS_OK && n==29);
    while(fscanf(f,"%31s",want)==1){aios_unit u;CHECK(at<n && aios_inventory_unit(g,ids[at++],&u)==AIOS_OK && !strcmp(u.key,want));}
    CHECK(at==29 && fclose(f)==0);
    /* A picture of them in rows of four, two or anything has the same names in it, and the graph stays as it is: rows and
       columns belong to the picture, and no fact speaks of them. */
    char *before=json(g,0);
    for(uint32_t wide=1;wide<=8;wide++) {
        char cell[32][8][32]={{{0}}};uint32_t seen=0;aios_unit u;
        for(uint32_t i=0;i<n;i++){CHECK(aios_inventory_unit(g,ids[i],&u)==AIOS_OK);(void)snprintf(cell[i/wide][i%wide],32,"%s",u.key);}
        for(uint32_t row=0;row<32;row++)for(uint32_t column=0;column<8;column++)
            if(cell[row][column][0]){uint32_t id;CHECK(aios_inventory_find(g,AIOS_UNIT_EU,cell[row][column],&id)==AIOS_OK && id==ids[seen]);seen++;}
        char *after=json(g,0);CHECK(seen==29 && !strcmp(before,after));free(after);
    }
    CHECK(!strstr(before,"\"row") && !strstr(before,"\"column") && !strstr(before,"\"layout"));free(before);
    /* None of it is a target; the device and its engines are. */
    uint32_t targets=0;
    for(uint32_t i=0;i<info(g).nodes;i++) {
        aios_unit u;CHECK(aios_inventory_unit(g,i,&u)==AIOS_OK);
        if(u.kind==AIOS_UNIT_EU || u.kind==AIOS_UNIT_SUBSLICE || u.kind==AIOS_UNIT_SLICE)CHECK(u.address==AIOS_ADDRESS_INVENTORY && u.restriction[0]);
        targets+=u.address==AIOS_ADDRESS_ENGINE;
    }
    CHECK(targets==5 && is(g,gpu,"engine.count",5) && is(g,gpu,"compute.engines",1) && is(g,gpu,"compute.capable",1) && is(g,node(g,AIOS_UNIT_ENGINE,"video1"),"engine.instance",1));
    CHECK(lacks(g,gpu,"eu.threads",AIOS_FACT_UNAVAILABLE) && lacks(g,gpu,"cache.levels",AIOS_FACT_UNAVAILABLE));
    /* The memory of the machine is one, whoever uses it. */
    const uint32_t shared=node(g,AIOS_UNIT_MEMORY_REGION,"system0");
    CHECK(relations(g,shared,AIOS_RELATION_BACKED)==1 && says(g,gpu,"gpu.attachment","integrated") && lacks(g,gpu,"memory.own_bytes",AIOS_FACT_UNAVAILABLE));
    CHECK(says(g,gpu,"gpu.driver","i915") && says(g,gpu,"gpu.nature","hardware") && is(g,gpu,"display.capable",1) && is(g,gpu,"display.connectors",2) && is(g,gpu,"gpu.accident",0));
    CHECK(is(g,node(g,AIOS_UNIT_CONNECTOR,"eDP-1"),"connector.modes",2) && says(g,node(g,AIOS_UNIT_CONNECTOR,"eDP-1"),"connector.first_mode","2560x1600") && is(g,node(g,AIOS_UNIT_CONNECTOR,"eDP-1"),"connector.internal",1));
    CHECK(is(g,0,"graphics.gpus",1) && count(g,AIOS_UNIT_GPU)==1 && count(g,AIOS_UNIT_ENDPOINT)==2);
    char *a=json(g,0),*b=json(g,AIOS_INVENTORY_STABLE);
    CHECK(strstr(a,"\"schema\":\"aios-inventory\",\"version\":1") && strstr(a,"connector.active") && !strstr(b,"connector.active") && strstr(a,"Example \\\"One\\\""));
    size_t length;char text[32768];
    CHECK(aios_inventory_summary(g,text,sizeof(text),&length)==AIOS_OK && strstr(text,"2 slices, 5 subslices, 29 execution units") && strstr(text,"5 of 10; without 1,3,5,7,9"));
    free(a);free(b);end(g);
}

/* --- answers that are wrong -------------------------------------------------------------------------- */
typedef int (*parser)(aios_inventory *,uint32_t,const unsigned char *,size_t);
static aios_inventory *empty(uint32_t *gpu) {
    aios_inventory_limits l;CHECK(aios_graph_limits(NULL,&l)==0);
    aios_inventory *g=aios_graph_open(&l);CHECK(g);
    const uint32_t m=aios_graph_node(g,AIOS_UNIT_MACHINE,NONE,"machine","");
    *gpu=aios_graph_node(g,AIOS_UNIT_GPU,m,"x","");
    return g;
}
static uint32_t refused(parser p,const unsigned char *b,size_t n,const char *fact) {
    uint32_t gpu;aios_inventory *g=empty(&gpu);
    unsigned char *exact=malloc(n?n:1);CHECK(exact);      /* so that a tool sees every byte beyond it */
    if(n)memcpy(exact,b,n);
    const int rc=p(g,gpu,exact,n);const uint32_t nodes=g->info.nodes;
    if(rc!=0)CHECK(rc==-1 && nodes==2 && lacks(g,gpu,fact,AIOS_FACT_CONTRADICTORY));
    free(exact);end(g);
    return rc!=0;
}
static int i915_memory(aios_inventory *g,uint32_t gpu,const unsigned char *b,size_t n){return aios_i915_memory(g,gpu,0,b,n);}
static int xe_memory(aios_inventory *g,uint32_t gpu,const unsigned char *b,size_t n){return aios_xe_memory(g,gpu,0,b,n);}
static void test_wrong(void) {
    unsigned char good[128],b[128];const size_t n=sparse(good);
    CHECK(!refused(aios_i915_topology,good,n,"eu.count"));
    for(size_t cut=0;cut<n;cut++)CHECK(refused(aios_i915_topology,good,cut,"eu.count"));
    static const struct {unsigned at,value;} bad[]={{2,0},{2,2000},{4,0},{4,65535},{6,0},{6,3000},{8,0},{8,60000},{8,9},{10,0},{10,65535},{12,3},{12,11},{12,65535},{14,1},{14,65535}};
    for(size_t i=0;i<sizeof(bad)/sizeof(bad[0]);i++){memcpy(b,good,n);u16(b+bad[i].at,bad[i].value);CHECK(refused(aios_i915_topology,b,n,"eu.count"));}
    /* Units inside of a slice that is not there are not counted, and it is said. */
    uint32_t gpu;aios_inventory *g=empty(&gpu);
    memcpy(b,good,n);b[16]=0x01;
    CHECK(aios_i915_topology(g,gpu,b,n)==0 && is(g,gpu,"eu.count",16) && lacks(g,gpu,"units.consistent",AIOS_FACT_CONTRADICTORY));end(g);
    unsigned char e[16+56*2];static const unsigned of[][2]={{0,0},{9,3}};const size_t m=engines(e,of,2);
    CHECK(!refused(aios_i915_engines,e,m,"engine.count") && refused(aios_i915_engines,e,m-1,"engine.count") && refused(aios_i915_engines,e,15,"engine.count"));
    g=empty(&gpu);CHECK(aios_i915_engines(g,gpu,e,m)==0 && node(g,AIOS_UNIT_ENGINE,"class9.3")!=NONE);end(g);
    e[3]=0x80;CHECK(refused(aios_i915_engines,e,m,"engine.count"));
    unsigned char r[16+2*88];const size_t k=regions(r,UINT64_C(8)<<30);
    CHECK(refused(i915_memory,r,k-1,"memory.own_bytes") && !refused(i915_memory,r,k,"memory.own_bytes"));
    g=empty(&gpu);CHECK(aios_i915_memory(g,gpu,0,r,k)==0 && is(g,gpu,"memory.own_bytes",UINT64_C(8)<<30) && says(g,gpu,"gpu.attachment","discrete") && relations(g,node(g,AIOS_UNIT_MEMORY_REGION,"device0"),AIOS_RELATION_BACKED)==0);end(g);
    /* Whatever comes: no byte outside is read (a sanitizer watches), nothing is added twice. */
    static const struct {parser p;const char *fact;} all[]={{aios_i915_topology,"eu.count"},{aios_i915_engines,"engine.count"},{i915_memory,"memory.own_bytes"},
        {aios_xe_config,"gpu.address_bits"},{xe_memory,"memory.own_bytes"},{aios_xe_gts,"gt.count"},{aios_xe_engines,"engine.count"},{aios_xe_topology,"eu.count"}};
    uint64_t x=88172645463325252u;uint32_t taken=0;
    for(int i=0;i<20000;i++) {
        size_t length;
        x^=x<<13;x^=x>>7;x^=x<<17;
        memcpy(b,good,n);length=(size_t)(x>>40)%(n+1);
        for(int j=0;j<3;j++)b[(x>>(8*j))%(j?16:n)]=(unsigned char)(x>>(24+8*j)&(j==2?3:255));
        const size_t p=(size_t)(x>>56)%8;
        taken+=!refused(all[p].p,b,i%4?n:length,all[p].fact);
    }
    CHECK(taken>100);
}
/* xe: two tiles, a media GT without units, masks that differ for geometry and compute. */
static void test_xe(void) {
    unsigned char m[8+2*88]={2},t[8+3*96]={3},e[8+4*32]={4},c[8+5*8]={5},k[256];size_t n=0;
    u16(m+8+88,1);u16(m+8+88+2,1);u64(m+8+8,UINT64_C(32)<<30);u64(m+8+88+8,UINT64_C(12)<<30);u64(m+8+88+24,UINT64_C(12)<<30);
    for(unsigned i=0;i<3;i++){u16(t+8+96*i,i==2);u16(t+8+96*i+2,i==1);u16(t+8+96*i+4,i);u64(t+8+96*i+16,2);}
    static const unsigned of[4][3]={{0,0,0},{4,0,1},{2,0,2},{5,0,0}};
    for(unsigned i=0;i<4;i++){u16(e+8+32*i,of[i][0]);u16(e+8+32*i+2,of[i][1]);u16(e+8+32*i+4,of[i][2]);}
    u64(c+8+8,1);u64(c+8+24,48);
#define MASK(gt,type,...) do {const unsigned char v_[]={__VA_ARGS__};memset(k+n,0,8);u16(k+n,gt);u16(k+n+2,type);k[n+4]=sizeof(v_);memcpy(k+n+8,v_,sizeof(v_));n+=8+sizeof(v_);} while(0)
    MASK(0,1,0x05,0x00);MASK(0,2,0x07,0x80);MASK(0,4,0xff,0x7f);MASK(1,1,0x00);MASK(1,2,0x30);MASK(1,16,0x0f);MASK(2,1,0x00);MASK(2,2,0x00);MASK(0,64,0xff);
    new_machine();processors("0\n");
#define ARC "pci0000:00/0000:00:01.0/0000:01:00.0/0000:02:01.0/0000:03:00.0"
    function("pci0000:00/0000:00:01.0","0x8086\n","0x1\n","0x060400\n",NULL);function("pci0000:00/0000:00:01.0/0000:01:00.0","0x8086\n","0x2\n","0x060400\n",NULL);
    function("pci0000:00/0000:00:01.0/0000:01:00.0/0000:02:01.0","0x8086\n","0x3\n","0x060400\n",NULL);function(ARC,"0x8086\n","0xe20b\n","0x030000\n","xe");
    entry(ARC,"drm","card0",NULL);entry(ARC,"drm","renderD128",NULL);put("query/renderD128/access","granted");
    put_bytes("query/renderD128/xe.memory",m,sizeof(m));put_bytes("query/renderD128/xe.gts",t,sizeof(t));put_bytes("query/renderD128/xe.engines",e,sizeof(e));
    put_bytes("query/renderD128/xe.config",c,sizeof(c));put_bytes("query/renderD128/xe.topology",k,n);
    aios_inventory *g=look();
    const uint32_t gpu=node(g,AIOS_UNIT_GPU,"0000:03:00.0"),g0=node(g,AIOS_UNIT_GT,"gt0"),g1=node(g,AIOS_UNIT_GT,"gt1"),g2=node(g,AIOS_UNIT_GT,"gt2");uint32_t inside;
    CHECK(count(g,AIOS_UNIT_TILE)==2 && parent(g,g1)==node(g,AIOS_UNIT_TILE,"tile1") && parent(g,g2)==parent(g,g0));
    CHECK(says(g,g0,"dss.geometry","0,2") && says(g,g0,"dss.compute","0-2,15") && is(g,g0,"dss.count",4) && is(g,g1,"dss.count",2) && is(g,g2,"dss.count",0));
    CHECK(is(g,gpu,"dss.count",6) && is(g,gpu,"eu.count",4*15+2*4) && !count(g,AIOS_UNIT_EU) && !count(g,AIOS_UNIT_SLICE));     /* one mask for all: a number, no list */
    CHECK(aios_inventory_inside(g,g0,AIOS_UNIT_SUBSLICE,NULL,0,&inside)==AIOS_OK && inside==4 && is(g,gpu,"engine.count",3) && is(g,gpu,"compute.engines",2) && is(g,gpu,"gpu.address_bits",48));
    CHECK(parent(g,node(g,AIOS_UNIT_ENGINE,"compute0"))==g1 && relations(g,g0,AIOS_RELATION_LOCAL)==1 && says(g,gpu,"gpu.attachment","discrete") && is(g,gpu,"memory.own_bytes",UINT64_C(12)<<30));
    /* The card has no connectors, and the way up is through three bridges. */
    CHECK(is(g,gpu,"display.capable",0) && parent(g,parent(g,gpu))==node(g,AIOS_UNIT_PCI_FUNCTION,"0000:02:01.0") && count(g,AIOS_UNIT_PCI_ROOT)==1);
    end(g);
    for(size_t cut=1;cut<n;cut++) {
        uint32_t id,ok=0;size_t at=0;
        while(at<cut && !ok){at+=8+k[at+4];ok=at==cut;}
        aios_inventory *x=empty(&id);CHECK((aios_xe_topology(x,id,k,cut)==0)==(ok!=0));end(x);
    }
}

/* --- many devices ------------------------------------------------------------------------------------- */
static void assess(const aios_inventory *g,aios_graphics_choice *c,aios_graphics_candidate *l,uint32_t *n) {
    CHECK(aios_graphics_assess(g,c,l,64,n)==AIOS_OK && *n<=64);
}
static const aios_graphics_candidate *of(const aios_graphics_candidate *l,uint32_t n,uint32_t role,uint32_t device) {
    for(uint32_t i=0;i<n;i++)if(l[i].role==role && l[i].device==device)return &l[i];
    CHECK(0);return NULL;
}
static void three(void){processors("0\n");igpu("granted","connected\n","enabled\n");board(1,1,129,"HDMI-A-1");board(2,2,130,NULL);}
static void test_many(void) {
    aios_graphics_choice c;aios_graphics_candidate l[64];uint32_t n;
    new_machine();three();
    /* What AMD's compute driver lists of the second board. */
    put("sys/class/kfd/kfd/topology/nodes/0/properties","cpu_cores_count 8\nsimd_count 0\n");
    put("sys/class/kfd/kfd/topology/nodes/2/properties","cpu_cores_count 0\nsimd_count 80\narray_count 4\nsimd_per_cu 2\ncu_per_simd_array 10\nmax_waves_per_simd 16\ndrm_render_minor 130\nnum_cp_queues 24\n");
    put("sys/class/kfd/kfd/topology/nodes/2/caches/0/properties","level 1\nsize 16\ncache_line_size 64\ntype 2\nsibling_map 1,1,0,\n");
    aios_inventory *g=look();
    const uint32_t i0=node(g,AIOS_UNIT_GPU,"0000:00:02.0"),a=node(g,AIOS_UNIT_GPU,"0000:01:00.0"),b=node(g,AIOS_UNIT_GPU,"0000:02:00.0");
    CHECK(count(g,AIOS_UNIT_GPU)==3 && is(g,0,"graphics.gpus",3) && count(g,AIOS_UNIT_ENDPOINT)==6 && is(g,0,"pci.functions",7));
    const uint32_t fa=parent(g,a),fb=parent(g,b);
    CHECK(fa!=fb && is(g,fa,"pci.device",0x73df) && is(g,fb,"pci.device",0x73df) && parent(g,fa)!=parent(g,fb));
    CHECK(is(g,fa,"pci.link_speed_maximum",16000) && is(g,fa,"pci.link_speed",2500) && lacks(g,fa,"pci.link_width",AIOS_FACT_UNAVAILABLE) && is(g,parent(g,fa),"pci.class",0x060400));
    CHECK(relations(g,node(g,AIOS_UNIT_PCI_FUNCTION,"0000:01:00.1"),AIOS_RELATION_FUNCTION)==1);
    CHECK(lacks(g,a,"units",AIOS_FACT_UNSUPPORTED) && lacks(g,a,"gpu.attachment",AIOS_FACT_UNAVAILABLE) && is(g,a,"memory.own_bytes",UINT64_C(12868124672)));
    CHECK(is(g,b,"units",80) && says(g,b,"gpu.attachment","discrete") && is(g,node(g,AIOS_UNIT_AGGREGATE,"compute units"),"count",40) && is(g,node(g,AIOS_UNIT_AGGREGATE,"wave slots"),"count",1280));
    CHECK(is(g,node(g,AIOS_UNIT_CACHE,"kfd0"),"cache.sharing",2) && is(g,node(g,AIOS_UNIT_CACHE,"kfd0"),"cache.bytes",16384));
    assess(g,&c,l,&n);
    CHECK(c.choice[AIOS_GRAPHICS_CONTINUE]==i0 && c.displays==1 && c.choice[AIOS_GRAPHICS_DISPLAY]==i0 && c.choice[AIOS_GRAPHICS_RENDER]==i0 && c.complete);
    CHECK(of(l,n,AIOS_GRAPHICS_DISPLAY,a)->verdict==AIOS_VERDICT_ELIGIBLE && of(l,n,AIOS_GRAPHICS_DISPLAY,b)->verdict==AIOS_VERDICT_EXCLUDED && of(l,n,AIOS_GRAPHICS_RENDER,b)->verdict==AIOS_VERDICT_ELIGIBLE);
    /* Two that could compute, and nothing that would put one before the other. */
    CHECK(c.choice[AIOS_GRAPHICS_COMPUTE]==NONE && c.ties[AIOS_GRAPHICS_COMPUTE]==2 && of(l,n,AIOS_GRAPHICS_COMPUTE,a)->verdict==AIOS_VERDICT_UNKNOWN);
    /* Connectors that are not in use, and one whose state can not be read. */
    end(g);
    put("sys/class/drm/card0-eDP-1/enabled","?\n");put("sys/devices/pci0000:00/0000:00:01.0/0000:01:00.0/aer_dev_fatal","TOTAL_ERR_FATAL 2\n");
    g=look();assess(g,&c,l,&n);
    CHECK(c.choice[AIOS_GRAPHICS_CONTINUE]==NONE && !c.complete && !c.displays && of(l,n,AIOS_GRAPHICS_CONTINUE,i0)->verdict==AIOS_VERDICT_UNKNOWN);
    CHECK(of(l,n,AIOS_GRAPHICS_RENDER,a)->verdict==AIOS_VERDICT_ELIGIBLE && strstr(of(l,n,AIOS_GRAPHICS_RENDER,a)->reason,"error") && c.ties[AIOS_GRAPHICS_RENDER]==2);
    end(g);
    /* The same devices, made in another order: the same graph. */
    const unsigned was=machines;char *first,*second;
    new_machine();processors("0\n");igpu("granted","connected\n","enabled\n");board(1,1,129,"HDMI-A-1");board(2,2,130,NULL);g=look();first=json(g,0);const uint64_t print=info(g).fingerprint;end(g);
    new_machine();board(2,2,130,NULL);board(1,1,129,"HDMI-A-1");igpu("granted","connected\n","enabled\n");processors("0\n");g=look();second=json(g,0);
    CHECK(machines==was+2 && !strcmp(first,second) && info(g).fingerprint==print);free(second);end(g);
    /* What changes by itself does not change the fingerprint; what does not, does. */
    put("proc/meminfo","MemTotal:       16384 kB\nMemAvailable:       7 kB\n");put("sys/class/drm/card0-DP-1/status","connected\n");
    g=look();second=json(g,0);CHECK(strcmp(first,second) && info(g).fingerprint==print);free(second);end(g);
    put("sys/bus/pci/devices/0000:02:00.0/device","0x73de\n");g=look();CHECK(info(g).fingerprint!=print);end(g);free(first);
}
static void test_others(void) {
    aios_graphics_choice c;aios_graphics_candidate l[64];uint32_t n;
    /* As Linux 7 showed it in QEMU: the entries are of the PCI function, the driver that draws is below it. */
    new_machine();processors("0\n");
    function("pci0000:00/0000:00:03.0","0x1af4\n","0x1050\n","0x030000\n","virtio-pci");
    entry("pci0000:00/0000:00:03.0","drm","card0",NULL);put("sys/devices/pci0000:00/0000:00:03.0/virtio1/status","0x0000000f\n");
    aios_inventory *carried=look();
    CHECK(says(carried,node(carried,AIOS_UNIT_GPU,"0000:00:03.0"),"gpu.driver","virtio-pci"));end(carried);
    point("sys/devices/pci0000:00/0000:00:03.0/virtio1/driver","../../../../bus/virtio/drivers/virtio_gpu");carried=look();
    CHECK(says(carried,node(carried,AIOS_UNIT_GPU,"0000:00:03.0"),"gpu.driver","virtio_gpu") && says(carried,node(carried,AIOS_UNIT_PCI_FUNCTION,"0000:00:03.0"),"pci.driver","virtio-pci"));end(carried);
    /* No driver, a hypervisor's device, a picture of the firmware, software, an accelerator, a virtual function. */
    new_machine();processors("0\n");put("proc/cpuinfo","flags : fpu nohypervisor hypervisor\n");
    function("pci0000:00/0000:00:03.0","0x10de\n","0x2684\n","0x030200\n",NULL);
    function("pci0000:00/0000:00:04.0","0x1af4\n","0x1050\n","0x038000\n","virtio-pci");
    entry("pci0000:00/0000:00:04.0/virtio1","drm","card1","virtio_gpu");screen("pci0000:00/0000:00:04.0/virtio1","card1","Virtual-1","connected\n","enabled\n");
    entry("platform/simple-framebuffer.0","drm","card0","simple-framebuffer");screen("platform/simple-framebuffer.0","card0","Unknown-1","connected\n","disabled\n");
    entry("faux/vkms","drm","card2","vkms");
    function("pci0000:00/0000:00:0b.0","0x8086\n","0x7d1d\n","0x120000\n","intel_vpu");entry("pci0000:00/0000:00:0b.0","accel","accel0",NULL);
    function("pci0000:00/0000:00:03.1","0x10de\n","0x2684\n","0x030200\n",NULL);point("sys/devices/pci0000:00/0000:00:03.1/physfn","../0000:00:03.0");
    put("query/accel0/access","denied");put("query/card1/access","granted");
    aios_inventory *g=look();
    CHECK(is(g,0,"machine.virtual",1) && is(g,0,"graphics.gpus",5) && count(g,AIOS_UNIT_ACCELERATOR)==1 && count(g,AIOS_UNIT_PLATFORM_DEVICE)==2);
    const uint32_t bare=node(g,AIOS_UNIT_GPU,"0000:00:03.0"),made=node(g,AIOS_UNIT_GPU,"0000:00:04.0"),fw=node(g,AIOS_UNIT_GPU,"simple-framebuffer.0"),soft=node(g,AIOS_UNIT_GPU,"vkms"),npu=node(g,AIOS_UNIT_ACCELERATOR,"0000:00:0b.0");
    CHECK(lacks(g,bare,"gpu.driver",AIOS_FACT_UNAVAILABLE) && lacks(g,bare,"display.capable",AIOS_FACT_UNAVAILABLE) && lacks(g,bare,"units",AIOS_FACT_UNSUPPORTED));
    CHECK(says(g,made,"gpu.nature","virtual") && says(g,made,"gpu.driver","virtio_gpu") && says(g,fw,"gpu.nature","firmware-framebuffer") && says(g,soft,"gpu.nature","software"));
    CHECK(is(g,node(g,AIOS_UNIT_GPU,"0000:00:03.1"),"gpu.virtual_function",1) && relations(g,parent(g,bare),AIOS_RELATION_VIRTUAL)==1);
    CHECK(lacks(g,node(g,AIOS_UNIT_ENDPOINT,"accel0"),"endpoint.access",AIOS_FACT_DENIED) && lacks(g,node(g,AIOS_UNIT_ENDPOINT,"card2"),"endpoint.access",AIOS_FACT_UNAVAILABLE));
    aios_unit u;CHECK(aios_inventory_unit(g,bare,&u)==AIOS_OK && u.address==AIOS_ADDRESS_INVENTORY && aios_inventory_unit(g,npu,&u)==AIOS_OK && u.address==AIOS_ADDRESS_DEVICE);
    assess(g,&c,l,&n);
    CHECK(c.choice[AIOS_GRAPHICS_CONTINUE]==made && of(l,n,AIOS_GRAPHICS_DISPLAY,bare)->verdict==AIOS_VERDICT_UNKNOWN && of(l,n,AIOS_GRAPHICS_DISPLAY,npu)->verdict==AIOS_VERDICT_EXCLUDED);
    CHECK(of(l,n,AIOS_GRAPHICS_COMPUTE,npu)->verdict==AIOS_VERDICT_EXCLUDED && of(l,n,AIOS_GRAPHICS_DISPLAY,fw)->software && c.choice[AIOS_GRAPHICS_RENDER]==NONE && !c.complete);
    end(g);
    /* May see the device, may not open it. */
    new_machine();processors("0\n");igpu("denied","connected\n","enabled\n");
    char path[256];(void)snprintf(path,sizeof(path),"%s/query/renderD128/i915.topology",machine);CHECK(unlink(path)==0);
    g=look();const uint32_t x=node(g,AIOS_UNIT_GPU,"0000:00:02.0");assess(g,&c,l,&n);
    CHECK(lacks(g,node(g,AIOS_UNIT_ENDPOINT,"renderD128"),"endpoint.access",AIOS_FACT_DENIED) && lacks(g,x,"eu.count",AIOS_FACT_UNSUPPORTED) && !count(g,AIOS_UNIT_EU));
    CHECK(of(l,n,AIOS_GRAPHICS_RENDER,x)->verdict==AIOS_VERDICT_EXCLUDED && c.choice[AIOS_GRAPHICS_CONTINUE]==x);
    end(g);
}

/* --- budgets, changes, wrong calls ------------------------------------------------------------------------ */
static void vanish(void *user,const char *part) {
    int *left=user;char path[256];
    if(strcmp(part,"pci") || !*left)return;
    (void)snprintf(path,sizeof(path),"%s/sys/bus/pci/devices/0000:0%d:00.0",machine,(*left)--);
    CHECK(unlink(path)==0);
}
static void slow(void *user,const char *part){(void)user;if(!strcmp(part,"machine"))(void)usleep(30000);}
static void test_budgets(void) {
    aios_inventory *g;aios_inventory_info i;
    new_machine();three();
    g=look();i=info(g);
    CHECK(!i.truncated && !i.changing && !i.restarts && i.recorded && i.peak_bytes<=8u<<20 && i.bytes<i.peak_bytes && i.peak_descriptors==1 && i.version==1);
    const uint32_t nodes=i.nodes;end(g);
    g=look_with((aios_inventory_config){.limits.nodes=20});i=info(g);CHECK(i.truncated && i.nodes==20);end(g);
    g=look_with((aios_inventory_config){.limits.facts=60});i=info(g);CHECK(i.truncated && i.facts==60);end(g);
    g=look_with((aios_inventory_config){.limits.relations=1});i=info(g);CHECK(i.truncated && i.relations==1);end(g);
    g=look_with((aios_inventory_config){.limits.entries=3});i=info(g);CHECK(i.truncated&AIOS_INVENTORY_CUT_PCI);end(g);
    g=look_with((aios_inventory_config){.limits.response_bytes=64});CHECK((info(g).truncated&AIOS_INVENTORY_CUT_GRAPHICS) && lacks(g,node(g,AIOS_UNIT_GPU,"0000:00:02.0"),"eu.count",AIOS_FACT_TRUNCATED));end(g);
    for(uint64_t arena=360<<10;arena<2<<20;arena+=64<<10) {
        aios_inventory_config c={.root=machine,.limits.arena_bytes=arena};
        const int rc=aios_inventory_create(&c,&g);
        CHECK(rc==AIOS_NOMEM || (rc==AIOS_OK && info(g).peak_bytes<=arena && (info(g).truncated || info(g).nodes==nodes)));
        if(g)end(g);
    }
    aios_inventory_config c={.root=machine,.limits.arena_bytes=1000};CHECK(aios_inventory_create(&c,&g)==AIOS_NOMEM && !g);
    g=look_with((aios_inventory_config){.limits.deadline_ns=20000000,.after=slow});CHECK(info(g).truncated&AIOS_INVENTORY_CUT_TIME);
    aios_graphics_choice choice;uint32_t n;CHECK(aios_graphics_assess(g,&choice,NULL,0,&n)==AIOS_OK && !choice.complete);end(g);
    /* A device goes while it is read: again from the start; if it never settles, that is said. */
    int left=2;
    g=look_with((aios_inventory_config){.after=vanish,.user=&left});i=info(g);CHECK(i.restarts==2 && !i.changing && i.nodes<nodes);end(g);
    new_machine();three();left=2;
    g=look_with((aios_inventory_config){.after=vanish,.user=&left,.limits.retries=1});i=info(g);CHECK(i.restarts==1 && i.changing);end(g);
    /* A pipe where a file should be, and a link out of the tree. */
    char path[256];
    new_machine();processors("0\n");(void)snprintf(path,sizeof(path),"%s/proc/sys/kernel/arch",machine);CHECK(unlink(path)==0 && mkfifo(path,0600)==0);
    point("sys/bus/pci/devices/0000:00:01.0","/etc");
    g=look();CHECK(lacks(g,0,"machine.architecture",AIOS_FACT_UNAVAILABLE) && lacks(g,node(g,AIOS_UNIT_PCI_FUNCTION,"0000:00:01.0"),"pci.path",AIOS_FACT_UNAVAILABLE) && lacks(g,node(g,AIOS_UNIT_PCI_FUNCTION,"0000:00:01.0"),"pci.vendor",AIOS_FACT_UNAVAILABLE));end(g);
    /* Wrong calls. */
    aios_unit u;aios_fact f;uint32_t id;size_t length;char small[4];
    CHECK(aios_inventory_create(NULL,NULL)==AIOS_INVALID && aios_inventory_create(&(aios_inventory_config){.root=""},&g)==AIOS_INVALID && !g);
    CHECK(aios_inventory_create(&(aios_inventory_config){.root=machine,.limits.retries=9},&g)==AIOS_INVALID && aios_inventory_destroy(NULL)==AIOS_INVALID);
    g=look();
    CHECK(aios_inventory_unit(g,info(g).nodes,&u)==AIOS_INVALID && aios_inventory_fact(g,0,1000,&f)==AIOS_INVALID && aios_inventory_get(g,0,"no.such",&f)==AIOS_INVALID);
    CHECK(aios_inventory_list(g,AIOS_UNIT_KINDS,NULL,0,&id)==AIOS_INVALID && aios_inventory_list(g,0,NULL,1,&id)==AIOS_INVALID && aios_inventory_find(g,0,"x",&id)==AIOS_INVALID && id==NONE);
    CHECK(aios_inventory_json(g,2,NULL,0,&length)==AIOS_INVALID && aios_inventory_json(g,0,small,4,&length)==AIOS_NOMEM && !strcmp(small,"{\"s") && aios_inventory_json(NULL,0,NULL,0,&length)==AIOS_INVALID);
    CHECK(!aios_unit_name(AIOS_UNIT_KINDS) && !strcmp(aios_unit_name(AIOS_UNIT_GPU),"gpu") && !aios_relation_name(99) && aios_graphics_assess(g,NULL,NULL,0,&id)==AIOS_INVALID);
    end(g);
}
/* The store by itself: circles can not be made, the same thing is there once. */
static void test_store(void) {
    uint32_t gpu;aios_inventory *g=empty(&gpu);aios_fact f;
    CHECK(aios_graph_node(g,AIOS_UNIT_MACHINE,NONE,"again","")==NONE && aios_graph_node(g,AIOS_UNIT_GPU,99,"x","")==NONE && aios_graph_node(g,AIOS_UNIT_GPU,0,"x","")==gpu);
    const uint32_t odd=aios_graph_node(g,AIOS_UNIT_GPU,0,"a\nb\xff","");
    CHECK(aios_graph_node(g,AIOS_UNIT_GPU,0,"a\nb\xff","")==odd && aios_graph_node(g,AIOS_UNIT_GPU,0,"a?b?","")==odd && g->info.nodes==3);
    aios_graph_missing(g,gpu,"n",AIOS_FACT_DENIED,"s",0,"r");aios_graph_number(g,gpu,"n",5,"","t",0);aios_graph_number(g,gpu,"n",6,"","t",0);aios_graph_missing(g,gpu,"n",AIOS_FACT_DENIED,"s",0,"r");
    CHECK(is(g,gpu,"n",5) && aios_inventory_fact(g,gpu,0,&f)==AIOS_OK && !strcmp(f.source,"t") && aios_inventory_fact(g,gpu,1,&f)==AIOS_INVALID);
    aios_graph_number(g,NONE,"n",5,"","t",0);aios_graph_relate(g,0,NONE,gpu,0);aios_graph_relate(g,0,gpu,77,0);CHECK(!g->info.relations && !g->info.truncated);
    for(uint32_t i=0;i<5000;i++){char k[16];(void)snprintf(k,sizeof(k),"%u",i);CHECK(aios_graph_node(g,AIOS_UNIT_EU,gpu,k,"")==i+3);}
    for(uint32_t i=0;i<5000;i++){char k[16];(void)snprintf(k,sizeof(k),"%u",i);CHECK(aios_graph_node(g,AIOS_UNIT_EU,gpu,k,"")==i+3);}
    CHECK(aios_graph_close(g)==0 && info(g).fingerprint);end(g);
}
static uint32_t descriptors(void){uint32_t n=0;DIR *d=opendir("/proc/self/fd");CHECK(d);while(readdir(d))n++;(void)closedir(d);return n;}
static void test_cycles(void) {
    new_machine();three();
    size_t length;static char text[1<<20];
    /* What the allocator keeps for each size counts as used, and is full after some rounds. */
    for(int i=0;i<100;i++) {
        aios_inventory *g=look();
        CHECK(aios_inventory_json(g,0,text,sizeof(text),&length)==AIOS_OK && aios_inventory_summary(g,text,sizeof(text),&length)==AIOS_OK);end(g);
    }
    const uint32_t fds=descriptors();const size_t before=mallinfo2().uordblks;uint64_t peak=0;size_t during=0;
    for(int i=0;i<300;i++) {
        aios_inventory *g=look();
        CHECK(aios_inventory_json(g,0,text,sizeof(text),&length)==AIOS_OK && aios_inventory_summary(g,text,sizeof(text),&length)==AIOS_OK);
        if(info(g).peak_bytes>peak)peak=info(g).peak_bytes;
        if(mallinfo2().uordblks>during)during=mallinfo2().uordblks;
        end(g);
    }
    const size_t after=mallinfo2().uordblks;
    printf("300 scans: heap %zu bytes before, %zu while one is held, %zu after; counted peak %llu; descriptors %u and %u; no children\n",before,during,after,(unsigned long long)peak,fds,descriptors());
    CHECK(descriptors()==fds && after<=before+256 && waitpid(-1,NULL,WNOHANG)==-1 && errno==ECHILD);
    /* And this system itself, whatever it is. */
    aios_inventory *g;CHECK(aios_inventory_create(NULL,&g)==AIOS_OK && !info(g).recorded);
    /* In a root for building packages there may be no /sys. */
    CHECK((count(g,AIOS_UNIT_PROCESSOR)>0)==(access("/sys/devices/system/cpu/online",R_OK)==0));end(g);
}
int main(void) {
    CHECK(mkdtemp(root));
    test_store();test_processors();test_sparse();test_wrong();test_xe();test_many();test_others();test_budgets();test_cycles();
    char remove[96];(void)snprintf(remove,sizeof(remove),"rm -rf -- '%s'",root);CHECK(system(remove)==0);
    SUITE_END("inventory");
    return 0;
}
