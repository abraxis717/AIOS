/* The Linux collector against recorded files: deterministic, no dependence on
   this machine's load. */
#define _POSIX_C_SOURCE 200809L
#include "aios/host.h"
#include "support/aios_test.h"
#include "support/test_platform.h"
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SECOND UINT64_C(1000000000)
static char root[]="/tmp/aios-host-XXXXXX";
static char proc_root[128],group_root[128];
static test_platform tp;
static aios_platform platform;

static void path_of(char *out,size_t n,const char *relative) {
    CHECK((size_t)snprintf(out,n,"%s/%s",root,relative)<n);
}
static void make_dir(const char *relative) {
    char p[256];path_of(p,sizeof(p),relative);CHECK(mkdir(p,0700)==0);
}
static void put(const char *relative,const char *text) {
    char p[256];path_of(p,sizeof(p),relative);
    FILE *f=fopen(p,"w");CHECK(f!=NULL);
    CHECK(fputs(text,f)>=0);CHECK(fclose(f)==0);
}
static void drop(const char *relative) {
    char p[256];path_of(p,sizeof(p),relative);CHECK(remove(p)==0);
}
/* Four processors; `busy` and `idle` ticks on each. */
static void put_stat(unsigned busy,unsigned idle) {
    char text[512];int n=snprintf(text,sizeof(text),"cpu  0 0 0 0 0 0 0 0\n");
    for(int c=0;c<4;c++)
        n+=snprintf(text+n,sizeof(text)-(size_t)n,"cpu%d %u 0 0 %u 0 0 0 0\n",c,busy,idle);
    snprintf(text+n,sizeof(text)-(size_t)n,"intr 1 2 3\n");
    put("proc/stat",text);
}
static aios_host_sampler *make_sampler(void) {
    aios_host_config c={SECOND,SECOND/10,proc_root,group_root,
                        AIOS_HOST_IGNORE_AFFINITY|AIOS_HOST_IGNORE_SELF_CPU};
    aios_host_sampler *s=NULL;
    CHECK(aios_host_sampler_create(&platform,&c,&s)==AIOS_OK && s);
    return s;
}
/* Prime with one reading, then measure half of every processor busy. */
static aios_resource_sample measure(uint32_t *signals) {
    aios_host_sampler *s=make_sampler();
    aios_resource_sample r;
    atomic_store(&tp.now_ns,10*SECOND);put_stat(100,100);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK);
    atomic_store(&tp.now_ns,11*SECOND);put_stat(150,150);
    CHECK(aios_host_sampler_sample(s,&r,signals)==AIOS_OK);
    CHECK(aios_host_sampler_destroy(s)==AIOS_OK);
    return r;
}
static void test_window_and_values(void) {
    aios_host_sampler *s=make_sampler();
    aios_resource_sample r;uint32_t signals=99;
    put_stat(100,100);atomic_store(&tp.now_ns,10*SECOND);
    CHECK(aios_host_sampler_sample(s,&r,&signals)==AIOS_OK);
    CHECK(r.quality==AIOS_SAMPLE_PENDING && !(signals&AIOS_HOST_SIGNAL_CPU));
    CHECK(r.timestamp_ns==10*SECOND && r.valid_until_ns==11*SECOND);
    atomic_store(&tp.now_ns,10*SECOND+SECOND/20);
    CHECK(aios_host_sampler_sample(s,&r,&signals)==AIOS_BUSY);
    CHECK(r.timestamp_ns==0 && signals==0);
    put_stat(125,175);atomic_store(&tp.now_ns,11*SECOND);
    CHECK(aios_host_sampler_sample(s,&r,&signals)==AIOS_OK);
    CHECK(r.quality==AIOS_SAMPLE_FRESH && r.capacity_cores==4.0);
    CHECK(r.external_busy_cores==1.0);                  /* 25 of 100 ticks */
    CHECK(r.available_bytes==2048*MIB && r.pressure==AIOS_PRESSURE_NORMAL);
    CHECK(signals==(AIOS_HOST_SIGNAL_MEMORY|AIOS_HOST_SIGNAL_CPU));
    /* Counters that go backwards (hotplug) re-establish the baseline. */
    put_stat(1,1);atomic_store(&tp.now_ns,12*SECOND);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK && r.quality==AIOS_SAMPLE_PENDING);
    CHECK(aios_host_sampler_destroy(s)==AIOS_OK);
}
/* A kernel that has not advanced its counters has not measured anything. */
static void test_unchanged_counters(void) {
    aios_host_sampler *s=make_sampler();
    aios_resource_sample r;uint32_t signals=99;
    put_stat(100,100);atomic_store(&tp.now_ns,30*SECOND);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK);
    atomic_store(&tp.now_ns,31*SECOND);
    CHECK(aios_host_sampler_sample(s,&r,&signals)==AIOS_BUSY);
    CHECK(r.timestamp_ns==0 && signals==0);
    /* Pressure or a broken input is not held back. */
    put("proc/pressure/memory","some avg10=50.00 total=1\n");
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK);
    CHECK(r.quality==AIOS_SAMPLE_PENDING && r.pressure==AIOS_PRESSURE_WARNING);
    drop("proc/pressure/memory");
    put("proc/meminfo","MemTotal: 1 kB\n");
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK && r.quality==AIOS_SAMPLE_INVALID);
    put("proc/meminfo","MemTotal: 4194304 kB\nMemAvailable: 2097152 kB\n");
    /* The baseline was kept: the next reading spans from the first one. */
    put_stat(125,175);atomic_store(&tp.now_ns,32*SECOND);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK && r.quality==AIOS_SAMPLE_FRESH);
    CHECK(r.external_busy_cores==1.0);
    CHECK(aios_host_sampler_destroy(s)==AIOS_OK);
}
static void test_optional_signals(void) {
    uint32_t signals=0;
    put("proc/pressure/memory","some avg10=25.00 total=1\nfull avg10=0.00 total=0\n");
    aios_resource_sample r=measure(&signals);
    CHECK(r.pressure==AIOS_PRESSURE_WARNING && (signals&AIOS_HOST_SIGNAL_PRESSURE));
    put("proc/pressure/memory","some avg10=40.00 total=1\nfull avg10=20.00 total=0\n");
    r=measure(&signals);CHECK(r.pressure==AIOS_PRESSURE_CRITICAL);
    put("proc/pressure/memory","garbage\n");
    r=measure(&signals);CHECK(r.pressure==AIOS_PRESSURE_UNKNOWN);
    drop("proc/pressure/memory");
    r=measure(&signals);
    CHECK(r.pressure==AIOS_PRESSURE_NORMAL && !(signals&AIOS_HOST_SIGNAL_PRESSURE));
    CHECK(r.quality==AIOS_SAMPLE_FRESH);               /* PSI is not required */
}
static void test_groups(void) {
    uint32_t signals=0;
    put("proc/self/cgroup","0::/app/worker\n");
    /* The parent holds the tighter limits. */
    put("cgroup/app/memory.max","1073741824\n");            /* 1 GiB */
    put("cgroup/app/memory.current","536870912\n");
    put("cgroup/app/memory.stat","anon 1\ninactive_file 134217728\n");
    put("cgroup/app/cpu.max","200000 100000\n");
    put("cgroup/app/worker/memory.max","max\n");
    put("cgroup/app/worker/cpu.max","max 100000\n");
    put("cgroup/app/worker/memory.pressure","some avg10=15.00 total=1\n");
    aios_resource_sample r=measure(&signals);
    CHECK(r.available_bytes==640*MIB);    /* 1024 - (512 - 128 reclaimable) */
    CHECK(r.capacity_cores==2.0);
    CHECK(r.external_busy_cores==0.0);   /* 2 idle processors cover the quota */
    CHECK(r.pressure==AIOS_PRESSURE_WARNING && r.quality==AIOS_SAMPLE_FRESH);
    CHECK((signals&AIOS_HOST_SIGNAL_GROUP_MEMORY) && (signals&AIOS_HOST_SIGNAL_GROUP_CPU));
    put("cgroup/app/worker/memory.max","134217728\n");      /* child now tighter */
    put("cgroup/app/worker/memory.current","201326592\n");  /* and exceeded */
    r=measure(&signals);CHECK(r.available_bytes==0);
    /* A limit that exists but cannot be read is not ignored. */
    drop("cgroup/app/worker/memory.current");
    r=measure(&signals);CHECK(r.quality==AIOS_SAMPLE_INVALID);
    put("cgroup/app/worker/memory.max","max\n");
    put("cgroup/app/cpu.max","nonsense\n");
    r=measure(&signals);CHECK(r.quality==AIOS_SAMPLE_INVALID);
    put("cgroup/app/cpu.max","max 100000\n");
    put("proc/self/cgroup","1:name=x:/legacy\n");         /* no unified hierarchy */
    r=measure(&signals);
    CHECK(r.quality==AIOS_SAMPLE_FRESH && r.available_bytes==2048*MIB);
    CHECK(!(signals&(AIOS_HOST_SIGNAL_GROUP_MEMORY|AIOS_HOST_SIGNAL_GROUP_CPU)));
}
static void test_missing_required_files(void) {
    uint32_t signals=0;
    put("proc/meminfo","MemTotal: 1 kB\n");                  /* no MemAvailable */
    aios_resource_sample r=measure(&signals);
    CHECK(r.quality==AIOS_SAMPLE_INVALID && !(signals&AIOS_HOST_SIGNAL_MEMORY));
    put("proc/meminfo","MemAvailable: 2097152 kB\n");
    aios_host_sampler *s=make_sampler();
    drop("proc/stat");atomic_store(&tp.now_ns,20*SECOND);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK && r.quality==AIOS_SAMPLE_INVALID);
    CHECK(aios_host_sampler_destroy(s)==AIOS_OK);
    aios_host_sampler *none=(aios_host_sampler*)1;
    aios_host_config bad={0,1,NULL,NULL,0};
    CHECK(aios_host_sampler_create(&platform,&bad,&none)==AIOS_INVALID && none==NULL);
    bad=(aios_host_config){1,0,NULL,NULL,0};
    CHECK(aios_host_sampler_create(&platform,&bad,&none)==AIOS_INVALID);
    CHECK(aios_host_sampler_sample(NULL,&r,NULL)==AIOS_INVALID);
    CHECK(aios_host_sampler_destroy(NULL)==AIOS_INVALID);
}
/* Between two readings of the CPU counters: silence, unless memory or the pressure
   signal is worse than the latest sample said. */
static void put_memory(unsigned mib) {
    char text[96];snprintf(text,sizeof(text),"MemTotal: 4194304 kB\nMemAvailable: %u kB\n",mib*1024);
    put("proc/meminfo",text);
}
static void test_watch(void) {
    aios_host_sampler *s=make_sampler();
    aios_resource_sample r;uint64_t next=0;uint32_t signals;
    aios_host_watch w={{512*MIB,256*MIB,0,0},SECOND/200,0};
    CHECK(aios_host_look(s,&next)==AIOS_INVALID);                   /* not watched */
    CHECK(aios_host_sampler_watch(s,&(aios_host_watch){{1,0,0,0},0,0})==AIOS_INVALID);
    CHECK(aios_host_sampler_watch(NULL,&w)==AIOS_INVALID && aios_host_sampler_watch(s,&w)==AIOS_OK);
    put_stat(100,100);atomic_store(&tp.now_ns,10*SECOND);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK && r.quality==AIOS_SAMPLE_PENDING);
    put_stat(125,175);atomic_store(&tp.now_ns,11*SECOND);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK && r.quality==AIOS_SAMPLE_FRESH);
    /* 1.5 GiB above the floor at 8 GiB/s. */
    CHECK(aios_host_look(s,&next)==0 && next==SECOND*3/16);
    /* Right after a sample nothing is read again. */
    put_memory(100);CHECK(aios_host_look(s,&next)==0 && next==SECOND*3/16);put_memory(2048);
    atomic_fetch_add(&tp.now_ns,SECOND/200);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_BUSY);
    put_memory(513);
    CHECK(aios_host_look(s,&next)==0 && next==SECOND/200);          /* never sooner */
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_BUSY);         /* less, but well */
    /* Below the first floor: once, with the CPU figures of the last window. */
    put_memory(400);
    CHECK(aios_host_look(s,&next)==1);
    CHECK(aios_host_sampler_sample(s,&r,&signals)==AIOS_OK && r.quality==AIOS_SAMPLE_FRESH);
    CHECK(r.available_bytes==400*MIB && r.external_busy_cores==1.0 && r.capacity_cores==4.0);
    CHECK(r.timestamp_ns==11*SECOND+SECOND/200 && (signals&AIOS_HOST_SIGNAL_CPU));
    CHECK(aios_host_look(s,&next)==0 && aios_host_sampler_sample(s,&r,NULL)==AIOS_BUSY);
    /* Better again is not for an early sample to say, nor is the same floor twice. */
    put_memory(2048);CHECK(aios_host_look(s,&next)==0 && aios_host_sampler_sample(s,&r,NULL)==AIOS_BUSY);
    put_memory(500);CHECK(aios_host_look(s,&next)==0 && aios_host_sampler_sample(s,&r,NULL)==AIOS_BUSY);
    put_memory(100);
    CHECK(aios_host_look(s,&next)==1 && next==UINT64_MAX);          /* no floor left */
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK && r.available_bytes==100*MIB);
    /* The window has not moved: the full sample measures all of it. */
    put_memory(2048);put_stat(175,225);atomic_store(&tp.now_ns,12*SECOND);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK && r.quality==AIOS_SAMPLE_FRESH && r.external_busy_cores==2.0);
    CHECK(aios_host_look(s,&next)==0);
    atomic_fetch_add(&tp.now_ns,SECOND/200);
    /* A pressure signal that is worse, too; one that is not readable is no health. */
    put("proc/pressure/memory","some avg10=60.00 avg60=0.00 avg300=0.00 total=1\nfull avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK && r.pressure!=AIOS_PRESSURE_NORMAL);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_BUSY);
    drop("proc/pressure/memory");
    drop("proc/meminfo");CHECK(aios_host_look(s,&next)==AIOS_INTERNAL);
    put_memory(2048);
    CHECK(aios_host_sampler_watch(s,NULL)==AIOS_OK && aios_host_look(s,&next)==AIOS_INVALID);
    put_memory(100);CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_BUSY);
    put_memory(2048);
    CHECK(aios_host_sampler_destroy(s)==AIOS_OK);
}
/* The limit of a group counts for the look, too. */
static void test_watch_group(void) {
    put("proc/self/cgroup","0::/app\n");
    put("cgroup/app/memory.max","1073741824\n");put("cgroup/app/memory.current","104857600\n");
    put("cgroup/app/memory.stat","inactive_file 0\n");
    aios_host_sampler *s=make_sampler();aios_resource_sample r;uint64_t next;
    aios_host_watch w={{0,0,256*MIB,0},1000,UINT64_C(1)<<30};
    CHECK(aios_host_sampler_watch(s,&w)==AIOS_OK);
    put_stat(100,100);atomic_store(&tp.now_ns,10*SECOND);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK && r.available_bytes==924*MIB);
    CHECK(aios_host_look(s,&next)==0 && next==UINT64_C(652343750));
    put("cgroup/app/memory.current","943718400\n");
    atomic_fetch_add(&tp.now_ns,1000);
    CHECK(aios_host_look(s,&next)==1);
    CHECK(aios_host_sampler_sample(s,&r,NULL)==AIOS_OK && r.available_bytes==124*MIB && r.quality==AIOS_SAMPLE_PENDING);
    put("cgroup/app/memory.current","unreadable\n");CHECK(aios_host_look(s,&next)==AIOS_INTERNAL);
    CHECK(aios_host_sampler_destroy(s)==AIOS_OK);
    drop("proc/self/cgroup");drop("cgroup/app/memory.max");drop("cgroup/app/memory.current");drop("cgroup/app/memory.stat");
}
static void never(void *user){(void)user;MUST(0);}
static void test_notifier(void) {
    aios_host_sampler *s=make_sampler();
    aios_host_notifier *n=(aios_host_notifier*)1;uint64_t notices=9;
    aios_host_notifier_config c={s,never,NULL,2*SECOND,2*SECOND,proc_root};
    CHECK(aios_host_notifier_create(&c,NULL)==AIOS_INVALID && aios_host_notifier_create(NULL,&n)==AIOS_INVALID && !n);
    CHECK(aios_host_notifier_create(&c,&n)==AIOS_REFUSED && !n);        /* no such file */
    put("proc/pressure/memory","some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
    CHECK(aios_host_notifier_create(&c,&n)==AIOS_REFUSED && !n);        /* a file, but not the kernel's */
    drop("proc/pressure/memory");
    c.window_ns=SECOND/10;CHECK(aios_host_notifier_create(&c,&n)==AIOS_INVALID);
    c.window_ns=2*SECOND;c.stall_ns=3*SECOND;CHECK(aios_host_notifier_create(&c,&n)==AIOS_INVALID);
    /* The real one, if this kernel has it. A window full of stalls never comes. */
    c.stall_ns=2*SECOND;c.signal_root=NULL;
    int rc=aios_host_notifier_create(&c,&n);
    CHECK(rc==AIOS_REFUSED || rc==AIOS_OK);
    if(rc==AIOS_OK)CHECK(aios_host_notifier_status(n,&notices)==AIOS_OK && !notices && aios_host_notifier_destroy(n)==AIOS_OK);
    printf("COUNTERS pressure_trigger available=%d\n",rc==AIOS_OK);
    CHECK(aios_host_notifier_status(NULL,&notices)==AIOS_INVALID && aios_host_notifier_destroy(NULL)==AIOS_INVALID);
    CHECK(aios_host_sampler_destroy(s)==AIOS_OK);
}
int main(void) {
    platform=test_platform_init(&tp);
    CHECK(mkdtemp(root)!=NULL);
    path_of(proc_root,sizeof(proc_root),"proc");
    path_of(group_root,sizeof(group_root),"cgroup");
    const char *dirs[]={"proc","proc/pressure","proc/self","cgroup","cgroup/app",
                        "cgroup/app/worker"};
    for(size_t i=0;i<sizeof(dirs)/sizeof(dirs[0]);i++)make_dir(dirs[i]);
    put("proc/meminfo","MemTotal: 4194304 kB\nMemAvailable: 2097152 kB\n");
    test_window_and_values();test_unchanged_counters();test_optional_signals();
    test_watch();test_watch_group();test_notifier();
    test_groups();
    test_missing_required_files();
    const char *files[]={"proc/meminfo","proc/self/cgroup","cgroup/app/memory.max",
        "cgroup/app/memory.current","cgroup/app/memory.stat","cgroup/app/cpu.max",
        "cgroup/app/worker/memory.max","cgroup/app/worker/cpu.max",
        "cgroup/app/worker/memory.pressure"};
    for(size_t i=0;i<sizeof(files)/sizeof(files[0]);i++)drop(files[i]);
    for(size_t i=sizeof(dirs)/sizeof(dirs[0]);i-->0;)drop(dirs[i]);
    CHECK(rmdir(root)==0);
    SUITE_END("host_linux");
    return 0;
}
