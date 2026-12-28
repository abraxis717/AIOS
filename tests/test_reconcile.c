/* What aiosctl reconcile says, for machines, plans and notes that are made here. The plan of
   the fixture was written by target_plan.py, so both sides agree on what a digest is made of. */
#include "../tools/aiosctl_reconcile.c"
#include "support/aios_test.h"

static char base[]="/tmp/aios-reconcile-XXXXXX";
static char root[64],said[1<<16],golden[8192];
static unsigned roots;

/* --- files and machines --------------------------------------------------------------------- */
static void place(char *path,size_t room,const char *name) {
    CHECK((size_t)snprintf(path,room,"%s/%s",root,name)<room);
    for(char *p=path+strlen(root)+1;(p=strchr(p,'/'));p++){*p=0;(void)mkdir(path,0700);*p='/';}
}
static void file(const char *name,const char *text) {
    char path[512];place(path,sizeof(path),name);
    FILE *f=fopen(path,"w");CHECK(f && fwrite(text,1,strlen(text),f)==strlen(text) && fclose(f)==0);
}
static void gone(const char *name){char path[512];place(path,sizeof(path),name);CHECK(unlink(path)==0);}
static void to(const char *name,const char *target){char path[512];place(path,sizeof(path),name);CHECK(symlink(target,path)==0);}
static void pci(const char *address,const char *vendor,const char *device,const char *class,const char *driver) {
    char name[256],other[256];
#define OF(entry,text) (void)snprintf(name,sizeof(name),"sys/devices/pci0000:00/%s/" entry,address);file(name,text)
    if(vendor){OF("vendor",vendor);}
    if(device){OF("device",device);}
    if(class){OF("class",class);}
    OF("numa_node","-1\n");
    if(driver){(void)snprintf(name,sizeof(name),"sys/devices/pci0000:00/%s/driver",address);(void)snprintf(other,sizeof(other),"/nowhere/%s",driver);to(name,other);}
    (void)snprintf(name,sizeof(name),"sys/bus/pci/devices/%s",address);(void)snprintf(other,sizeof(other),"../../../devices/pci0000:00/%s",address);to(name,other);
}
#define GPU "0000:00:02.0"
static void empty_machine(void) {
    (void)snprintf(root,sizeof(root),"%s/%u",base,roots++);CHECK(mkdir(root,0700)==0);
    file("proc/sys/kernel/arch","x86_64\n");file("proc/sys/kernel/osrelease","6.99.0-test\n");
    file("proc/cpuinfo","processor\t: 0\nmodel name\t: Example\nflags\t\t: fpu sse2 avx2\n");file("proc/self/status","Cpus_allowed_list:\t0\n");
    file("proc/meminfo","MemTotal:       16384 kB\nMemFree:  1024 kB\nMemAvailable:       2048 kB\n");
    file("sys/devices/system/cpu/possible","0\n");file("sys/devices/system/cpu/present","0\n");file("sys/devices/system/cpu/online","0\n");
    file("usr/lib/modules/6.99.0-test/modules.dep","kernel/drivers/gpu/drm/i915/i915.ko.zst: kernel/x.ko\nkernel/drivers/gpu/drm/xe/xe.ko.zst:\n");
    file("usr/lib/modules/6.99.0-test/modules.builtin","kernel/fs/ext4/ext4.ko\n");
    pci("0000:00:14.3","0x8086\n","0x34f0\n","0x028000\n","iwlwifi");
}
static void notebook(void){empty_machine();pci(GPU,"0x8086\n","0x8a5a\n","0x030000\n","i915");}

/* --- plans and notes ------------------------------------------------------------------------------ */
static void swap(char *text,size_t room,const char *from,const char *into) {
    char *at=strstr(text,from);const size_t a=strlen(from),b=strlen(into);
    if(!at){fprintf(stderr,"nothing to change: %s\n",from);CHECK(0);return;}
    CHECK(strlen(text)+b<room+a);
    memmove(at+b,at+a,strlen(at+a)+1);memcpy(at,into,b);
}
/* With a digest that fits to whatever is in it. */
static void sign(char *text) {
    char error[200],hex[65],old[65];output o={malloc(PLAN_BYTES),0,PLAN_BYTES,0};
    json *j=aios_json_parse(text,strlen(text),error,sizeof(error));
    CHECK(j && o.b && text_of(j,"digest"));
    canonical(&o,j,1);aios_sha256_hex(o.b,o.n,hex);
    (void)snprintf(old,sizeof(old),"%s",text_of(j,"digest"));swap(text,sizeof(golden),old,hex);
    free(o.b);aios_json_free(j);
}
static void note_of(const char *plan) {
    char text[1024],hex[65],error[200];
    if(!plan){file("usr/share/aios/target/image.json","{\"schema\":\"aios-image-target\",\"version\":1,\"mode\":\"portable\",\"profile\":\"desktop\",\"architecture\":\"x86_64\",\"policy_sha256\":\"264ba78536954d0d312a1f8c886d2c8b6b5878dc9e3fb41f855c867ae9c1d66d\",\"plan_digest\":null,\"plan_file_sha256\":null}");return;}
    json *j=aios_json_parse(plan,strlen(plan),error,sizeof(error));CHECK(j);
    aios_sha256_hex(plan,strlen(plan),hex);
    (void)snprintf(text,sizeof(text),"{\"schema\":\"aios-image-target\",\"version\":1,\"mode\":\"target\",\"profile\":\"desktop\",\"architecture\":\"x86_64\",\"policy_sha256\":\"%s\",\"plan_digest\":\"%s\",\"plan_file_sha256\":\"%s\"}",
        text_of(j,"policy_sha256"),text_of(j,"digest"),hex);
    aios_json_free(j);file("usr/share/aios/target/image.json",text);
}
static void image(const char *plan){file("usr/share/aios/target/plan.json",plan);note_of(plan);}

/* --- questions ---------------------------------------------------------------------------------------- */
static uint32_t scans;
static aios_inventory_config how;
static int scan(const char *of,aios_inventory **g){aios_inventory_config c=how;c.root=of;scans++;return aios_inventory_create(&c,g);}
static int ask(const char *plan) {
    char path[128];(void)snprintf(path,sizeof(path),"%s/said",base);
    CHECK(fflush(stdout)==0);
    const int keep=dup(1),out=open(path,O_RDWR|O_CREAT|O_TRUNC,0600);CHECK(keep>=0 && out>=0 && dup2(out,1)==1);
    scans=0;
    const int rc=ctl_judge(plan,root,scan);
    CHECK(fflush(stdout)==0 && dup2(keep,1)==1 && close(keep)==0);
    const ssize_t n=pread(out,said,sizeof(said)-1,0);CHECK(n>0 && close(out)==0);said[n]=0;
    return rc;
}
#define SAYS(word) do {if(!strstr(said,word)){fprintf(stderr,"line %d: no \"%s\" in\n%s",__LINE__,word,said);CHECK(0);}} while(0)
#define WITHOUT(word) do {if(strstr(said,word)){fprintf(stderr,"line %d: \"%s\" in\n%s",__LINE__,word,said);CHECK(0);}} while(0)
/* The verdict is one line, and the status goes with it. */
#define VERDICT(plan,word) do { \
    const int rc_=ask(plan);const int good_=!strcmp(word,"MATCH") || !strcmp(word,"PORTABLE"); \
    SAYS("\nRECONCILE=" word "\nCHANGES=NONE\n");CHECK(rc_==!good_ && strstr(strstr(said,"RECONCILE=")+1,"RECONCILE=")==NULL); \
} while(0)
#define DIGEST "6bfe0d44c6b13ff6e68022f2f46b9fc03589e225bbd2637ed93e58f1ae7eab25"

static void test_digest(void) {
    char hex[65],long_text[200];
    aios_sha256_hex("",0,hex);CHECK(!strcmp(hex,"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    aios_sha256_hex("abc",3,hex);CHECK(!strcmp(hex,"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    aios_sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",56,hex);CHECK(!strcmp(hex,"248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    memset(long_text,'a',sizeof(long_text));
    aios_sha256_hex(long_text,64,hex);CHECK(!strcmp(hex,"ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"));
}
static void test_match(void) {
    notebook();image(golden);
    VERDICT(NULL,"MATCH");SAYS("AS PLANNED  gpu " GPU);SAYS("module xe is in");SAYS("PLAN_DIGEST=" DIGEST "\nIMAGE_PLAN_DIGEST=" DIGEST "\nPLAN_INTEGRITY=image-note\n");CHECK(scans==1);
    WITHOUT("NOTE");WITHOUT("UNKNOWN");
    /* The same device on another bus number, and the same machine asked for a second time. */
    empty_machine();pci("0000:00:03.0","0x8086\n","0x8a5a\n","0x030000\n","xe");image(golden);
    VERDICT(NULL,"MATCH");SAYS("NOTE  gpu 0x8086:0x8a5a: at another bus number");VERDICT(NULL,"MATCH");
}
static void test_differs(void) {
    empty_machine();image(golden);VERDICT(NULL,"DIFFERS");SAYS("planned 1, found 0");
    notebook();pci("0000:01:00.0","0x1002\n","0x73df\n","0x030000\n","amdgpu");image(golden);VERDICT(NULL,"DIFFERS");SAYS("(0x1002:0x73df): not in the plan");
    notebook();pci("0000:01:00.0","0x8086\n","0x8a5a\n","0x030000\n","i915");image(golden);VERDICT(NULL,"DIFFERS");SAYS("planned 1, found 2");
    empty_machine();pci(GPU,"0x8086\n","0x8a5a\n","0x030000\n",NULL);image(golden);VERDICT(NULL,"DIFFERS");SAYS("no driver is bound to it");
    empty_machine();pci(GPU,"0x8086\n","0x8a5a\n","0x030000\n","vfio-pci");image(golden);VERDICT(NULL,"DIFFERS");SAYS("bound to vfio-pci, which was not planned");
    notebook();image(golden);file("proc/cpuinfo","processor\t: 0\nflags\t\t: fpu sse2 hypervisor\n");VERDICT(NULL,"DIFFERS");SAYS("planned for a physical one, found a virtual machine");
    notebook();image(golden);file("proc/sys/kernel/arch","aarch64\n");VERDICT(NULL,"DIFFERS");SAYS("planned x86_64, found aarch64");
    notebook();image(golden);file("usr/lib/modules/6.99.0-test/modules.dep","kernel/i915.ko:\n");VERDICT(NULL,"DIFFERS");SAYS("module xe: not in this system");
}
/* --- a look that decides nothing ------------------------------------------------------------------- */
static void vanish(void *user,const char *part) {
    unsigned *left=user;char name[64];
    if(strcmp(part,"pci") || !*left)return;
    (void)snprintf(name,sizeof(name),"sys/bus/pci/devices/0000:0%u:00.0",(*left)--);gone(name);
}
static void slow(void *user,const char *part){(void)user;if(!strcmp(part,"machine"))(void)usleep(30000);}
static void test_unsteady(void) {
    /* A second device goes in every attempt. What the last one saw agrees, or does not: neither is said. */
    for(int missing=0;missing<2;missing++) {
        unsigned left=2;
        if(missing)empty_machine();else notebook();
        pci("0000:01:00.0","0x8086\n","0x1901\n","0x060400\n",NULL);pci("0000:02:00.0","0x8086\n","0x1901\n","0x060400\n",NULL);image(golden);
        how=(aios_inventory_config){.after=vanish,.user=&left,.limits.retries=1};
        VERDICT(NULL,"UNKNOWN");SAYS("devices came or went");WITHOUT("AS PLANNED");WITHOUT("DIFFERS");WITHOUT("found 0");CHECK(!left);
        /* It has settled since: the answer is one again. */
        how=(aios_inventory_config){0};
        if(missing)VERDICT(NULL,"DIFFERS");else VERDICT(NULL,"MATCH");
    }
    /* With enough attempts it settles while it is read. */
    unsigned left=2;notebook();pci("0000:01:00.0","0x8086\n","0x1901\n","0x060400\n",NULL);pci("0000:02:00.0","0x8086\n","0x1901\n","0x060400\n",NULL);image(golden);
    how=(aios_inventory_config){.after=vanish,.user=&left};VERDICT(NULL,"MATCH");
    how=(aios_inventory_config){0};
}
static void test_incomplete(void) {
    for(int missing=0;missing<2;missing++) {
        if(missing)empty_machine();else notebook();
        pci("0000:01:00.0","0x8086\n","0x1901\n","0x060400\n",NULL);image(golden);
        how=(aios_inventory_config){.limits.entries=1};VERDICT(NULL,"UNKNOWN");SAYS("could not be read completely");WITHOUT("DIFFERS");WITHOUT("AS PLANNED");
        how=(aios_inventory_config){.limits.deadline_ns=20000000,.after=slow};VERDICT(NULL,"UNKNOWN");WITHOUT("DIFFERS");WITHOUT("AS PLANNED");
        how=(aios_inventory_config){.limits.arena_bytes=1000};VERDICT(NULL,"UNKNOWN");SAYS("the machine could not be read");
        how=(aios_inventory_config){0};
    }
    /* The bus is not there to be listed: that the device is missing was not seen. */
    empty_machine();image(golden);gone("sys/bus/pci/devices/0000:00:14.3");
    {char path[512];place(path,sizeof(path),"sys/bus/pci/devices");CHECK(rmdir(path)==0);}
    VERDICT(NULL,"UNKNOWN");SAYS("could not be listed");WITHOUT("DIFFERS");
    /* A function that does not say what it is could be the one that is missing; it does not hide what was seen. */
    empty_machine();pci(GPU,NULL,NULL,"0x030000\n","i915");image(golden);VERDICT(NULL,"UNKNOWN");SAYS("do not say what they are");SAYS("does not say which device it is");SAYS("UNKNOWN  gpu 0x8086:0x8a5a: planned 1, found 0");
    notebook();pci("0000:00:1f.0","0x8086\n","0x1\n",NULL,NULL);image(golden);VERDICT(NULL,"UNKNOWN");
    empty_machine();pci(GPU,"0x8086\n","0x8a5a\n","0x030000\n",NULL);pci("0000:00:1f.0","0x8086\n","0x1\n",NULL,NULL);image(golden);VERDICT(NULL,"DIFFERS");
    /* That a module is missing takes both lists; that the machine is virtual takes its processor. */
    notebook();image(golden);gone("usr/lib/modules/6.99.0-test/modules.builtin");VERDICT(NULL,"MATCH");
    file("usr/lib/modules/6.99.0-test/modules.dep","kernel/i915.ko:\n");VERDICT(NULL,"UNKNOWN");SAYS("module xe: the list of modules can not be read");
    /* Who asks may not open it: no statement about the machine, and no agreement either. */
    notebook();image(golden);
    to("sys/devices/pci0000:00/" GPU "/drm/renderD128/device","../..");to("sys/class/drm/renderD128","../../devices/pci0000:00/" GPU "/drm/renderD128");
    file("query/renderD128/access","denied");VERDICT(NULL,"UNKNOWN");SAYS("may not open renderD128");WITHOUT("DIFFERS");
    file("query/renderD128/access","granted");VERDICT(NULL,"MATCH");
}
/* --- plans ------------------------------------------------------------------------------------------------ */
static void refused(const char *from,const char *into,int resign,const char *why) {
    char text[sizeof(golden)];
    memcpy(text,golden,sizeof(text));swap(text,sizeof(text),from,into);
    if(resign)sign(text);
    notebook();image(golden);file("usr/share/aios/target/plan.json",text);VERDICT(NULL,"UNKNOWN");SAYS(why);WITHOUT("AS PLANNED");CHECK(!scans);
}
static void test_plans(void) {
    static const struct {const char *from,*into,*why;} wrong[]={
        {"aios-target-plan","aios-other-plan","no target plan"},{"\"version\": 1","\"version\": 2","of a version"},{"\"version\": 1","\"version\": 1.0","of a version"},
        {"\"version\": 1","\"version\": true","of a version"},{"\"mode\": \"target\"","\"mode\": \"both\"","a mode"},{"\"mode\": \"target\"","\"mode\": \"portable\"","names no machine"},
        {"\"desktop\"","\"server\"","an image that does not"},{"\"x86_64\"","\"aarch64\"","without an image"},{"\"os\": \"linux\"","\"os\": \"plan9\"","without an image"},
        {"\"count\": 1","\"count\": 0","one of its devices"},{"\"count\": 1","\"count\": -1","one of its devices"},{"\"count\": 1","\"count\": 1.5","one of its devices"},
        {"\"count\": 1","\"count\": 65","one of its devices"},{"\"count\": 1","\"count\": 4294967297","one of its devices"},{"\"count\": 1","\"count\": \"1\"","one of its devices"},
        {"\"0x8086\"","\"8086\"","one of its devices"},{"\"0x8086\"","\"0x80860\"","one of its devices"},{"\"0x8086\"","\"0X8086\"","one of its devices"},{"\"kind\": \"gpu\"","\"kind\": \"disk\"","one of its devices"},
        {"\"groups\": [","\"groups\": 1, \"more\": [","something is missing"},{"\"i915\",","\"../x\",","one of its devices"},{"\"groups\": [\n    \"intel-graphics\"\n  ]","\"groups\": {}","one of its lists"},
        {"\"vulkan-intel\"\n","\"vulkan-intel\", \"vulkan-intel\"\n","one of its lists"},{"\"vulkan-intel\"\n","\"$(x)\"\n","one of its lists"},{"\"unknown\": []","\"unknown\": null","one of its lists"},
        {"\"policy_sha256\": \"264b","\"policy_sha256\": \"XX4b","no digest"},{"\"0000:00:02.0\"","\"0000:00:02.9\"","its evidence"},{"\"virtual\": false","\"virtual\": 0","its evidence"},
        {"\"system\": \"linux\"","\"system\": \"plan9\"","its evidence"}};
    for(size_t i=0;i<sizeof(wrong)/sizeof(*wrong);i++)refused(wrong[i].from,wrong[i].into,1,wrong[i].why);
    /* Well formed, and not what the digest was made of; or with none that could be one. */
    refused("\"0x8a5a\"","\"0x8a5b\"",0,"not what its digest");refused("\"unknown\": []","\"unknown\": [\"source-virtual\"]",0,"not what its digest");
    refused(DIGEST,"6bfe0d44",0,"no digest");refused("\"digest\": \"" DIGEST "\"","\"digest\": null",0,"no digest");
    refused("{\n","[\n",0,"plan.json");refused("\"count\": 1,","\"count\": 1, \"count\": 1,",0,"appears twice");
    /* Devices, or modules of the plan, that are no list at all once were skipped, and the rest agreed. */
    char text[sizeof(golden)];memcpy(text,golden,sizeof(text));
    char *a=strstr(text,"\"devices\": ["),*b=strstr(text,"\"digest\"");CHECK(a && b);
    a+=strlen("\"devices\": ");memcpy(a,"{},",3);memset(a+3,' ',(size_t)(b-a)-3);sign(text);
    notebook();image(text);VERDICT(NULL,"UNKNOWN");SAYS("no list of devices");
    /* An open question about which devices there are is one here as well; others are repeated. */
    memcpy(text,golden,sizeof(text));swap(text,sizeof(text),"\"unknown\": []","\"unknown\": [\"device-undescribed\"]");sign(text);
    notebook();image(text);VERDICT(NULL,"UNKNOWN");SAYS("without knowing all devices");
    pci("0000:01:00.0","0x1002\n","0x73df\n","0x030000\n","amdgpu");VERDICT(NULL,"UNKNOWN");WITHOUT("DIFFERS");
    memcpy(text,golden,sizeof(text));swap(text,sizeof(text),"\"unknown\": []","\"unknown\": [\"of-a-later-planner\"]");sign(text);notebook();image(text);VERDICT(NULL,"UNKNOWN");
    memcpy(text,golden,sizeof(text));swap(text,sizeof(text),"\"unknown\": []","\"unknown\": [\"source-virtual\"]");sign(text);notebook();image(text);VERDICT(NULL,"DIFFERS");
    file("proc/cpuinfo","processor\t: 0\nflags\t\t: fpu sse2 hypervisor\n");VERDICT(NULL,"MATCH");SAYS("NOTE  the plan says of itself: source-virtual");
}
/* --- which plan, and whose ---------------------------------------------------------------------------------- */
static void test_metadata(void) {
    char path[512],other[sizeof(golden)],given[128];
    /* Nothing that says so is no claim to be portable; a note that says so is. */
    notebook();VERDICT(NULL,"UNKNOWN");SAYS("nothing here says whether");SAYS("PLAN_INTEGRITY=none");CHECK(!scans);
    note_of(NULL);VERDICT(NULL,"PORTABLE");SAYS("PLAN_DIGEST=none\nIMAGE_PLAN_DIGEST=none\nPLAN_INTEGRITY=image-note\n");CHECK(!scans);
    file("usr/share/aios/target/plan.json",golden);VERDICT(NULL,"UNKNOWN");SAYS("the image says that it has none");
    /* A plan that nothing vouches for, one that is lost, one that was exchanged for another good one. */
    notebook();image(golden);gone("usr/share/aios/target/image.json");VERDICT(NULL,"UNKNOWN");SAYS("nothing vouches for the plan");CHECK(!scans);
    note_of(golden);gone("usr/share/aios/target/plan.json");VERDICT(NULL,"UNKNOWN");SAYS("plan.json: it is not there");SAYS("IMAGE_PLAN_DIGEST=" DIGEST);
    memcpy(other,golden,sizeof(other));swap(other,sizeof(other),"\"0x8a5a\"","\"0x46a6\"");sign(other);
    file("usr/share/aios/target/plan.json",other);VERDICT(NULL,"UNKNOWN");SAYS("not the plan that the image was built with");CHECK(!scans);
    memcpy(other,golden,sizeof(other));swap(other,sizeof(other),"\"0000:00:02.0\"","\"0000:00:03.0\"");         /* outside of the digest, and still changed */
    file("usr/share/aios/target/plan.json",other);VERDICT(NULL,"UNKNOWN");SAYS("not the plan that the image was built with");
    static const struct {const char *from,*into;} wrong[]={{"\"version\":1","\"version\":2"},{"aios-image-target","aios-image"},{"\"mode\":\"target\"","\"mode\":\"portable\""},{"\"mode\":\"target\"","\"mode\":\"any\""},
        {"\"x86_64\"","\"x86\""},{"\"desktop\"","\"core\""},{"\"plan_digest\":\"6bfe","\"plan_digest\":\"0bfe"},{"\"plan_file_sha256\":\"","\"plan_file_sha256\":\"0"},{"{","{\"more\":1,"}};
    for(size_t i=0;i<sizeof(wrong)/sizeof(*wrong);i++) {
        char text[2048];notebook();image(golden);place(path,sizeof(path),"usr/share/aios/target/image.json");
        document d=load(path,NOTE_BYTES);CHECK(d.state==FOUND && d.length<sizeof(text));memcpy(text,d.text,d.length);text[d.length]=0;drop(&d);
        swap(text,sizeof(text),wrong[i].from,wrong[i].into);file("usr/share/aios/target/image.json",text);VERDICT(NULL,"UNKNOWN");CHECK(!scans);
    }
    /* Damaged in other ways: no file, a pipe, too long, empty. None of them is "no plan". */
    notebook();image(golden);gone("usr/share/aios/target/plan.json");place(path,sizeof(path),"usr/share/aios/target/plan.json");
    CHECK(mkfifo(path,0600)==0);VERDICT(NULL,"UNKNOWN");SAYS("it is no file");CHECK(unlink(path)==0 && mkdir(path,0700)==0);VERDICT(NULL,"UNKNOWN");CHECK(rmdir(path)==0);
    CHECK(symlink("plan.json",path)==0);VERDICT(NULL,"UNKNOWN");CHECK(unlink(path)==0);
    file("usr/share/aios/target/plan.json","");VERDICT(NULL,"UNKNOWN");
    file("usr/share/aios/target/plan.json",golden);CHECK(truncate(path,PLAN_BYTES+1)==0);VERDICT(NULL,"UNKNOWN");SAYS("longer than it may be");
    if(geteuid()!=0) {          /* root may read all */
        notebook();note_of(NULL);place(path,sizeof(path),"usr/share/aios/target/plan.json");path[strlen(path)-strlen("/plan.json")]=0;
        CHECK(chmod(path,0)==0);VERDICT(NULL,"UNKNOWN");SAYS("may not read it");CHECK(chmod(path,0700)==0);VERDICT(NULL,"PORTABLE");
        note_of(golden);file("usr/share/aios/target/plan.json",golden);place(path,sizeof(path),"usr/share/aios/target/plan.json");CHECK(chmod(path,0)==0);VERDICT(NULL,"UNKNOWN");SAYS("may not read it");
    }
    /* A plan that is handed over is never answered with the one inside, nor with success for an image that was not built with it. */
    (void)snprintf(given,sizeof(given),"%s/given.json",base);
    memcpy(other,golden,sizeof(other));swap(other,sizeof(other),"\"0x8a5a\"","\"0x46a6\"");sign(other);
    FILE *f=fopen(given,"w");CHECK(f && fputs(golden,f)>=0 && fclose(f)==0);
    notebook();VERDICT(given,"MATCH");SAYS("only the machine is compared");SAYS("PLAN_INTEGRITY=own-digest");SAYS("IMAGE_PLAN_DIGEST=unknown");
    image(golden);VERDICT(given,"MATCH");WITHOUT("NOTE");SAYS("IMAGE_PLAN_DIGEST=" DIGEST);
    image(other);VERDICT(given,"UNKNOWN");SAYS("Build an image with it");SAYS("AS PLANNED  gpu");SAYS("PLAN_DIGEST=" DIGEST);WITHOUT("IMAGE_PLAN_DIGEST=" DIGEST);
    VERDICT(NULL,"DIFFERS");                   /* the one inside is for another device, and says so */
    notebook();note_of(NULL);VERDICT(given,"UNKNOWN");SAYS("made for no particular machine, and not for this plan");
    file("usr/share/aios/target/image.json","{}");VERDICT(given,"UNKNOWN");
    f=fopen(given,"w");CHECK(f && fputs(other,f)>=0 && fclose(f)==0);notebook();image(golden);VERDICT(given,"DIFFERS");SAYS("Build an image with it");
    VERDICT("/nowhere/plan.json","UNKNOWN");SAYS("it is not there");CHECK(!scans);
    /* The portable plan, for a system that says that it was made so, and for one that does not. */
    static const char bare[]="{\"schema\":\"aios-target-plan\",\"version\":1,\"mode\":\"portable\",\"profile\":\"desktop\",\"target\":{\"os\":\"linux\",\"architecture\":\"x86_64\"},\"devices\":[],\"groups\":[],\"packages\":[],\"own_packages\":[],\"modules\":[],\"unknown\":[],"
        "\"policy_sha256\":\"264ba78536954d0d312a1f8c886d2c8b6b5878dc9e3fb41f855c867ae9c1d66d\",\"digest\":\"" DIGEST "\"}";
    memset(other,0,sizeof(other));memcpy(other,bare,sizeof(bare));sign(other);f=fopen(given,"w");CHECK(f && fputs(other,f)>=0 && fclose(f)==0);
    notebook();VERDICT(given,"UNKNOWN");image(golden);VERDICT(given,"UNKNOWN");notebook();note_of(NULL);VERDICT(given,"PORTABLE");CHECK(!scans);
}
int main(void) {
    FILE *f=fopen(AIOS_SOURCE_DIR "/tests/fixtures/targets/intel-notebook.plan","r");CHECK(f);
    const size_t n=fread(golden,1,sizeof(golden)-1,f);CHECK(n>500 && n<sizeof(golden)-1 && fclose(f)==0);
    CHECK(mkdtemp(base));
    test_digest();test_match();test_differs();test_unsteady();test_incomplete();test_plans();test_metadata();
    char remove[96];(void)snprintf(remove,sizeof(remove),"rm -rf -- '%s'",base);CHECK(system(remove)==0);
    SUITE_END("reconcile");
    return 0;
}
