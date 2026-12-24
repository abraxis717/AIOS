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
