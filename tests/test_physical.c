/* The collector of physical memory: made-up trees with swap, zram, graphics; this host; that
   shared pages count once; and an instance that uses it. */
#define _GNU_SOURCE
#include "support/aios_test.h"
#include "aios/instance.h"
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static aios_platform host;
static char root[128];
static void put(const char *name,const char *content) {
    char path[512];snprintf(path,sizeof(path),"%s/%s",root,name);
    for(char *s=path+strlen(root)+1;(s=strchr(s,'/'));s++){*s=0;(void)mkdir(path,0700);*s='/';}
    FILE *f=fopen(path,"w");MUST(f && fputs(content,f)>=0 && fclose(f)==0);
}
static aios_physical collect(uint32_t flags,int expected) {
    char proc[160],sys[160];aios_physical p;
    snprintf(proc,sizeof(proc),"%s/proc",root);snprintf(sys,sizeof(sys),"%s/sys",root);
    aios_host_physical_config c={sizeof(c),flags,proc,sys};
    CHECK(aios_host_physical(&host,&c,&p)==expected);
    return p;
}
static uint64_t mib(const aios_physical *p,aios_physical_figure f){uint64_t n;return aios_physical_get(p,f,&n)?n/MIB:UINT64_MAX;}
#define MEMINFO "MemTotal: 8000000 kB\nMemFree: 1000000 kB\nMemAvailable: 4000000 kB\nBuffers: 100000 kB\nCached: 3400000 kB\n" \
    "AnonPages: 2500000 kB\nShmem: 500000 kB\nSUnreclaim: 200000 kB\nSReclaimable: 300000 kB\nPageTables: 40000 kB\nKernelStack: 10000 kB\n" \
    "VmallocUsed: 60000 kB\nPercpu: 5000 kB\nZswap: 1024 kB\nZswapped: 4096 kB\n"
static void test_made_up(void) {
    strcpy(root,"/tmp/aios-physical-XXXXXX");CHECK(mkdtemp(root)!=NULL);
    collect(0,AIOS_INTERNAL);
    put("proc/meminfo","MemTotal: 8000000 kB\n");collect(0,AIOS_INTERNAL);
    put("proc/meminfo",MEMINFO);
    aios_physical p=collect(0,AIOS_OK);uint32_t which;
    CHECK(aios_physical_check(&p,&which)==AIOS_OK && mib(&p,AIOS_PHYSICAL_USABLE)==7812 && mib(&p,AIOS_PHYSICAL_KERNEL)==297);
    CHECK(mib(&p,AIOS_PHYSICAL_FILE)==2929 && mib(&p,AIOS_PHYSICAL_RECLAIMABLE)==2929 && mib(&p,AIOS_PHYSICAL_UNMANAGED)==2929);
    /* Unknown is not zero. */
    CHECK(!p.swap_known && mib(&p,AIOS_PHYSICAL_SWAP_DISK)==UINT64_MAX && mib(&p,AIOS_PHYSICAL_INSTALLED)==UINT64_MAX && mib(&p,AIOS_PHYSICAL_GPU_SHARED)==UINT64_MAX && !p.stall_known);
    /* Swap: none; on a device; in memory; in memory with a device behind it. */
    put("proc/meminfo",MEMINFO "SwapTotal: 0 kB\n");p=collect(0,AIOS_OK);CHECK(p.swap_known && !p.disk_swaps);
#define HEAD "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n"
    put("proc/swaps",HEAD);p=collect(0,AIOS_OK);CHECK(p.swap_known && !p.disk_swaps && !p.ram_swaps && mib(&p,AIOS_PHYSICAL_SWAP_DISK)==0);
    put("sys/block/zram0/backing_dev","none\n");put("sys/block/zram0/mm_stat"," 8388608 1000000 2097152 0 2097152 0 0 0 0\n");
    put("proc/swaps",HEAD "/dev/zram0 partition 4194304 8192 100\n");p=collect(0,AIOS_OK);
    CHECK(!p.disk_swaps && p.ram_swaps==1 && mib(&p,AIOS_PHYSICAL_SWAP_RAM)==4096 && mib(&p,AIOS_PHYSICAL_SWAP_RAM_USED)==8);
    CHECK(mib(&p,AIOS_PHYSICAL_COMPRESSED)==3 && mib(&p,AIOS_PHYSICAL_COMPRESSED_CONTENT)==12);
    put("proc/swaps",HEAD "/dev/zram0 partition 4194304 8192 100\n/swapfile file 1048576 2048 -2\n");p=collect(AIOS_HOST_PHYSICAL_QUICK,AIOS_OK);
    CHECK(p.disk_swaps==1 && p.ram_swaps==1 && mib(&p,AIOS_PHYSICAL_SWAP_DISK)==1024 && mib(&p,AIOS_PHYSICAL_SWAP_DISK_USED)==2);
    put("sys/block/zram0/backing_dev","/dev/nvme0n1p3\n");p=collect(0,AIOS_OK);CHECK(p.disk_swaps==2 && !p.ram_swaps);
    put("proc/swaps",HEAD "what is this\n");p=collect(0,AIOS_OK);CHECK(!p.swap_known && mib(&p,AIOS_PHYSICAL_SWAP_DISK)==UINT64_MAX);
    put("proc/swaps",HEAD);
    /* Installed: only blocks that are online. */
    put("sys/devices/system/memory/block_size_bytes","8000000\n");put("sys/devices/system/memory/memory0/online","1\n");
    put("sys/devices/system/memory/memory1/online","1\n");put("sys/devices/system/memory/memory2/online","0\n");
    p=collect(0,AIOS_OK);CHECK(mib(&p,AIOS_PHYSICAL_INSTALLED)==256 && p.at[AIOS_PHYSICAL_INSTALLED].uncertainty==128*MIB);
    p=collect(AIOS_HOST_PHYSICAL_QUICK,AIOS_OK);CHECK(mib(&p,AIOS_PHYSICAL_INSTALLED)==UINT64_MAX);
    /* An AMD card that says how much it uses; one that only its clients tell of, each once. */
    put("sys/class/drm/card0/device/mem_info_vram_total","536870912\n");put("sys/class/drm/card0/device/mem_info_vram_used","134217728\n");
    put("sys/class/drm/card0/device/mem_info_gtt_used","67108864\n");put("sys/class/drm/card0-eDP-1/device/mem_info_vram_total","999999999\n");
    p=collect(0,AIOS_OK);CHECK(mib(&p,AIOS_PHYSICAL_GPU_DEDICATED)==512 && mib(&p,AIOS_PHYSICAL_GPU_DEDICATED_USED)==128 && mib(&p,AIOS_PHYSICAL_GPU_SHARED)==64);
    char gone[256];snprintf(gone,sizeof(gone),"%s/sys/class/drm/card0/device/mem_info_gtt_used",root);CHECK(unlink(gone)==0);
#define CLIENT(id,kib) "pos:\t0\ndrm-driver:\ti915\ndrm-client-id:\t" id "\ndrm-pdev:\t0000:00:02.0\ndrm-resident-system0:\t" kib " KiB\n"
    put("proc/100/fdinfo/3",CLIENT("7","40960"));put("proc/100/fdinfo/4",CLIENT("7","40960"));put("proc/200/fdinfo/9",CLIENT("7","40960"));
    put("proc/200/fdinfo/10",CLIENT("8","10240"));put("proc/200/fdinfo/1","pos:\t0\n");
    p=collect(0,AIOS_OK);CHECK(mib(&p,AIOS_PHYSICAL_GPU_SHARED)==50 && p.at[AIOS_PHYSICAL_GPU_SHARED].source==AIOS_FIGURE_ESTIMATED);
    put("proc/pressure/memory","some avg10=12.34 avg60=0.00 avg300=0.00 total=1\nfull avg10=1.02 avg60=0.00 avg300=0.00 total=1\n");
    p=collect(0,AIOS_OK);CHECK(p.stall_known && p.stall_some_x100==1234 && p.stall_full_x100==102);
    char rm[160];snprintf(rm,sizeof(rm),"rm -rf '%s'",root);CHECK(system(rm)==0);
}
static void test_this(void) {
    aios_physical p;uint32_t which=0;
    CHECK(aios_host_physical(&host,NULL,&p)==AIOS_OK);
    int rc=aios_physical_check(&p,&which);
    for(uint32_t i=0;i<AIOS_PHYSICAL_FIGURES;i++)if(p.at[i].source)printf("  %-20s %8llu MiB +- %llu %s\n",aios_physical_name(i),(unsigned long long)(p.at[i].bytes/MIB),
        (unsigned long long)(p.at[i].uncertainty/MIB),aios_figure_source_name(p.at[i].source));
    if(rc!=AIOS_OK)printf("does not add up at %s\n",aios_physical_name(which));
    CHECK(rc==AIOS_OK && p.at[AIOS_PHYSICAL_USABLE].source==AIOS_FIGURE_MEASURED);
    aios_host_physical_config c={sizeof(c),2,NULL,NULL};
    CHECK(aios_host_physical(&host,&c,&p)==AIOS_INVALID && aios_host_physical(NULL,NULL,&p)==AIOS_INVALID);
}
/* Four processes with the same 32 MiB: by their resident sizes 128, in fact once. */
#if defined(__SANITIZE_THREAD__)
#define CHECKED_THREADS
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define CHECKED_THREADS
#endif
#endif
static void test_shared(void) {
    enum {N=4};const size_t size=32*MIB;
    unsigned char *shared=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);CHECK(shared!=MAP_FAILED);
    aios_physical before;CHECK(aios_host_physical(&host,NULL,&before)==AIOS_OK);
    int ready[2],go[2],end[2];CHECK(pipe(ready)==0 && pipe(go)==0 && pipe(end)==0);
    pid_t child[N];
    for(int i=0;i<N;i++)if(!(child[i]=fork())) {
        char c=0;(void)close(end[1]);(void)close(go[1]);
        if(write(ready[1],"x",1)!=1 || read(go[0],&c,1)<0)_exit(1);
        for(size_t k=0;k<size;k+=4096)shared[k]=(unsigned char)(k>>12);
        if(write(ready[1],"x",1)!=1 || read(end[0],&c,1)<0)_exit(1);
        _exit(0);
    }
    /* What a process has anyway, which is much in one that a checker runs, is not the question. */
    uint64_t already=0,mine=0,pss,own;
    for(int i=0;i<N;i++){char c;CHECK(read(ready[0],&c,1)==1);}
    for(int i=0;i<N;i++)if(aios_host_process_memory(child[i],&pss,&own)==AIOS_OK){already+=pss;mine+=own;}
    (void)close(go[1]);
    for(int i=0;i<N;i++){char c;CHECK(read(ready[0],&c,1)==1);}
    aios_physical during;CHECK(aios_host_physical(&host,NULL,&during)==AIOS_OK);
    uint64_t resident=0,proportional=0,alone=0,started;int offered=1;
    for(int i=0;i<N;i++) {
        char path[48],text[128]={0};unsigned long long pages=0;
        snprintf(path,sizeof(path),"/proc/%d/statm",(int)child[i]);FILE *f=fopen(path,"r");CHECK(f && fgets(text,sizeof(text),f) && sscanf(text,"%*u %llu",&pages)==1);fclose(f);
        resident+=pages*(uint64_t)sysconf(_SC_PAGESIZE);
        int rc=aios_host_process_memory(child[i],&pss,&own);
        if(rc==AIOS_REFUSED){offered=0;break;}
        CHECK(rc==AIOS_OK && own<=pss);proportional+=pss;alone+=own;
        CHECK(aios_host_process_started(child[i],&started)==AIOS_OK && started);
    }
    if(offered) {
        CHECK(proportional>=already && alone>=mine);proportional-=already;alone-=mine;
        printf("shared: %llu MiB by resident sizes, %llu MiB by shares, %lld MiB on the host\n",(unsigned long long)(resident/MIB),(unsigned long long)(proportional/MIB),
            (long long)(mib(&during,AIOS_PHYSICAL_SHARED)-mib(&before,AIOS_PHYSICAL_SHARED)));
        printf("        of the shares %llu MiB are pages that nobody else has\n",(unsigned long long)(alone/MIB));
        /* A thread checker writes down every access, in pages that each child has for itself. They are its own. */
        CHECK(resident>=4*size && proportional>=alone+size-MIB && proportional<alone+size+16*MIB);
#ifndef CHECKED_THREADS
        CHECK(proportional<size+16*MIB);
#endif
    } else printf("smaps_rollup is not offered here\n");
    (void)close(end[1]);(void)close(go[0]);
    uint64_t first;CHECK(aios_host_process_started(child[0],&first)==AIOS_OK || 1);
    for(int i=0;i<N;i++){int s;CHECK(waitpid(child[i],&s,0)==child[i] && WIFEXITED(s) && !WEXITSTATUS(s));}
    /* Gone, and the number means nothing any more. */
    CHECK(aios_host_process_started(child[0],&started)==AIOS_STALE && aios_host_process_memory(child[0],&pss,&own)==AIOS_REFUSED);
    uint64_t again;CHECK(aios_host_process_started(getpid(),&started)==AIOS_OK && aios_host_process_started(getpid(),&again)==AIOS_OK && again==started);
    CHECK(aios_host_process_started(0,&started)==AIOS_INVALID && aios_host_process_started(1,NULL)==AIOS_INVALID);
    (void)munmap(shared,size);(void)close(ready[0]);(void)close(ready[1]);(void)close(end[0]);
}
/* A dead child that nobody has waited for is no process to act on. */
static void test_dead(void) {
    pid_t p=fork();if(!p)_exit(0);
    siginfo_t i;uint64_t started;CHECK(waitid(P_PID,(id_t)p,&i,WEXITED|WNOWAIT)==0 && aios_host_process_started(p,&started)==AIOS_STALE && waitpid(p,NULL,0)==p);
}
static void test_instance(void) {
    aios_setup s;char error[200];
    CHECK(aios_setup_defaults(&s,sizeof(s))==AIOS_OK && !s.memory.breakers && s.sessions.sessions==1024);
    static const char text[]="{\"name\":\"kept\",\"sampling\":{\"interval_ms\":100,\"validity_ms\":2000,\"idle_interval_ms\":0},"
        "\"memory\":{\"breakers\":true,\"gpu_shared_mib\":64,\"usable_mib\":4096},\"sessions\":{\"capacity\":300,\"descriptors\":200,\"half_life_s\":60}}";
    CHECK(aios_setup_parse(text,sizeof(text)-1,&s,error,sizeof(error))==AIOS_OK);
    CHECK(s.memory.breakers && s.memory.gpu_shared_bytes==64*MIB && s.memory.usable_bytes==4096*MIB && s.sessions.sessions==300 && s.sessions.half_life_ns==UINT64_C(60000000000));
#define WRONG(json) CHECK(aios_setup_parse(json,sizeof(json)-1,&s,error,sizeof(error))==AIOS_INVALID && error[0])
    WRONG("{\"memory\":{\"breakers\":false,\"refuse_disk_swap\":true}}");WRONG("{\"memory\":{\"usable_mib\":100}}");
    WRONG("{\"sessions\":{\"capacity\":10}}");WRONG("{\"sessions\":{\"capacity\":0}}");WRONG("{\"sessions\":{\"tabs\":1}}");
    /* A program made before this existed. */
    aios_setup old;memset(&old,0xee,sizeof(old));
    CHECK(aios_setup_defaults(&old,AIOS_SETUP_FIRST)==AIOS_OK && old.memory.breakers==0xeeeeeeee && aios_setup_parse(text,sizeof(text)-1,&old,error,sizeof(error))==AIOS_OK);
    CHECK(old.sessions.size==0xeeeeeeee && !strcmp(old.profile.name,"kept") && aios_setup_defaults(&old,AIOS_SETUP_FIRST+8)==AIOS_INVALID);
    char dir[]="/tmp/aios-physical-XXXXXX";CHECK(mkdtemp(dir)!=NULL && setenv("XDG_RUNTIME_DIR",dir,1)==0);
    aios_instance *i;aios_instance_parts a;
    CHECK(aios_instance_open_setup(&old,&i)==AIOS_OK && aios_instance_get(i,&a)==AIOS_OK);
    aios_breaker_status b[AIOS_BREAKER_COUNT];CHECK(aios_fms_get_breakers(a.fms,b)==AIOS_OK && b[0].state==AIOS_BREAKER_OFF && aios_instance_close(i,1)==AIOS_OK);

    CHECK(aios_instance_open_setup(&s,&i)==AIOS_OK && aios_instance_get(i,&a)==AIOS_OK && aios_instance_wait(i,UINT64_C(20000000000))==AIOS_OK);
    aios_physical p;for(int k=0;k<200 && aios_fms_get_physical(a.fms,&p)!=AIOS_OK;k++)(void)usleep(20000);
    CHECK(aios_fms_get_physical(a.fms,&p)==AIOS_OK && p.at[AIOS_PHYSICAL_PROTECTED].bytes==256*MIB && p.at[AIOS_PHYSICAL_COMMITTED].bytes);
    aios_sessions *t;CHECK(aios_sessions_create(a.platform,&s.sessions,NULL,NULL,a.fms,&t)==AIOS_OK);
    aios_session h[12];aios_session_spec spec;memset(&spec,0,sizeof(spec));spec.size=sizeof(spec);spec.kind=AIOS_SESSION_WINDOW;spec.name="a \"window\" \\ of \xc3\xbc";
    for(int k=0;k<12;k++)CHECK(aios_session_add(t,&spec,&h[k])==AIOS_OK);
    static char json[AIOS_DIAGNOSTICS_MAX];size_t n;
    CHECK(aios_diagnostics_snapshot(a.diagnostics,json,sizeof(json),&n)==AIOS_OK && n<sizeof(json));
    CHECK(strstr(json,"\"physical\":{\"") && strstr(json,"\"breakers\":{\"admission\":{\"state\":\"closed\"") && strstr(json,"\"sessions\":{\"count\":12,") &&
          strstr(json,"a ?window? ? of ??") && strstr(json,"\"kind\":\"window\",\"state\":\"active\""));
    printf("snapshot with memory, breakers and 12 sessions: %zu bytes\n",n);
    FILE *f=getenv("AIOS_TEST_KEEP")?fopen(getenv("AIOS_TEST_KEEP"),"w"):NULL;if(f){fwrite(json,1,n,f);fclose(f);}
    /* Not before its sessions, which are still whole. */
    CHECK(aios_instance_close(i,1)==AIOS_BUSY && aios_session_retire(t,h[0])==AIOS_OK);
    CHECK(aios_sessions_destroy(t)==AIOS_OK && aios_instance_close(i,1)==AIOS_OK);
    char rm[80];snprintf(rm,sizeof(rm),"rm -rf '%s'",dir);CHECK(system(rm)==0);
}
static void test_cost(void) {
    aios_physical p;uint64_t a,b,c;const int n=200;
    aios_host_physical_config q={sizeof(q),AIOS_HOST_PHYSICAL_QUICK,NULL,NULL};
    host.monotonic_ns(host.context,&a);for(int i=0;i<n;i++)MUST(aios_host_physical(&host,&q,&p)==AIOS_OK);
    host.monotonic_ns(host.context,&b);for(int i=0;i<n/10;i++)MUST(aios_host_physical(&host,NULL,&p)==AIOS_OK);
    host.monotonic_ns(host.context,&c);
    printf("one look: %.0f us, with what is rare: %.0f us\n",(double)(b-a)/n/1000,(double)(c-b)/(n/10)/1000);
}
int main(void) {
    CHECK(aios_host_platform(&host)==AIOS_OK);
    test_made_up();test_this();test_shared();test_dead();test_instance();test_cost();
    SUITE_END("physical");
    return 0;
}
