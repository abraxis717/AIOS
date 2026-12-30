/* What the kernel enforces: control groups v2, with real processes. Needs AIOS_GROUP, the
   directory of a delegated group with no process in it, which `aios-run --delegate` provides.
   Without it nothing is tested and nothing is claimed: the result is SKIPPED (77). */
#define _GNU_SOURCE
#include "support/aios_test.h"
#include "support/process_rig.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static process_rig r;
static const char *group;
#define T r.t
#define SECOND UINT64_C(1000000000)
static aios_processes_stats stats(void){aios_processes_stats s;MUST(aios_processes_get_stats(r.p,&s)==AIOS_OK);return s;}
static uint32_t groups(char *one,size_t size) {
    DIR *d=opendir(group);uint32_t n=0;MUST(d);
    for(struct dirent *e;(e=readdir(d))!=NULL;)if(e->d_type==DT_DIR && e->d_name[0]!='.'){n++;if(one)snprintf(one,size,"%s",e->d_name);}
    closedir(d);
    return n;
}
static uint64_t number(const char *leaf,const char *file) {
    char path[1024],text[64]="";
    snprintf(path,sizeof(path),"%s/%s/%s",group,leaf,file);
    FILE *f=fopen(path,"r");MUST(f && fgets(text,sizeof(text),f));fclose(f);
    return strncmp(text,"max",3)==0?UINT64_MAX:strtoull(text,NULL,10);
}
/* Where the program finds itself, from its first instruction on, and which limits are there. */
static void test_placement(void) {
    aios_workload_spec s=guest_spec();s.ceiling_bytes=48*MIB+123;s.tasks=7;s.declared_bytes=MIB;
    aios_launch l=*guest_launch("report",NULL,1);aios_workload h;
    s.ready=AIOS_READY_AT_ONCE;s.ready_line=NULL;
    CHECK(guest_start(&r,&s,&l,&h)==AIOS_OK);
    char leaf[300],line[700];
    CHECK(groups(leaf,sizeof(leaf))==1 && stats().groups==1);
    CHECK(number(leaf,"memory.max")==48*MIB && number(leaf,"memory.swap.max")==0 && number(leaf,"memory.oom.group")==1);
    CHECK(number(leaf,"pids.max")==7 && number(leaf,"cgroup.max.descendants")==0);
    guest_until(&r,h,AIOS_WORKLOAD_ENDED);
    const char *text=guest_said(&r,h,0),*own=strstr(text,"cgroup=0::");
    CHECK(own);
    const char *path=strstr(group,"/sys/fs/cgroup");CHECK(path);
    snprintf(line,sizeof(line),"cgroup=0::%s/%s\n",path+strlen("/sys/fs/cgroup"),leaf);
    if(strcmp(own,line)!=0)fprintf(stderr,"%s%s",own,line);
    CHECK(strcmp(own,line)==0);
    CHECK(groups(NULL,0)==0 && stats().groups==0);                    /* gone with it */
    aios_workload_snapshot q=guest_look(&r,h);
    CHECK(q.charge==AIOS_CHARGE_RETURNED && q.reclaimed_bytes==64*MIB && q.ceiling_bytes==48*MIB);
    CHECK((q.known&AIOS_WORKLOAD_KNOWS_PEAK) && q.peak_bytes>0 && q.peak_bytes<48*MIB);
    CHECK(aios_workload_retire(T,h)==AIOS_OK);
}
static void test_memory(void) {
    aios_ledger_class before=rig_class(&r.g,AIOS_MEMORY_ALL);
    /* Within its limit: what the kernel charges it moves from reserved to used. */
    aios_workload h=guest_running(&r,NULL,"eat","24");
    aios_workload_snapshot q;
    do {guest_step(&r,h);q=guest_look(&r,h);} while(q.current_bytes<24*MIB);
    const uint32_t all=AIOS_WORKLOAD_KNOWS_PID|AIOS_WORKLOAD_KNOWS_CEILING|AIOS_WORKLOAD_KNOWS_CURRENT|AIOS_WORKLOAD_KNOWS_PEAK|
        AIOS_WORKLOAD_KNOWS_CACHED|AIOS_WORKLOAD_KNOWS_RESIDENT|AIOS_WORKLOAD_KNOWS_TASKS;
    CHECK((q.known&all)==all && q.ceiling_bytes==64*MIB && q.current_bytes<40*MIB && q.peak_bytes>=q.current_bytes && q.tasks==1);
    CHECK(q.drawn_bytes==q.current_bytes-q.cached_bytes && q.reserved_bytes==64*MIB);
    aios_ledger_class now=rig_class(&r.g,AIOS_MEMORY_ALL);
    CHECK(now.reserved+now.committed==before.reserved+before.committed+64*MIB);
    /* More of the group. */
    aios_workload_usage u;CHECK(aios_workload_get_usage(T,h,&u)==AIOS_OK);
    const uint32_t must=AIOS_USAGE_KNOWS_CPU|AIOS_USAGE_KNOWS_PARTS|AIOS_USAGE_KNOWS_EVENTS|AIOS_USAGE_KNOWS_SOFT;
    CHECK((u.known&must)==must && u.cpu_ns && u.anonymous_bytes>=20*MIB && u.anonymous_bytes+u.file_bytes+u.shared_bytes<=q.current_bytes+8*MIB);
    CHECK(u.soft_limit_bytes==UINT64_MAX && !u.soft_events && (!(u.known&AIOS_USAGE_KNOWS_SWAP) || !u.swap_bytes));
    CHECK(aios_workload_drain(T,h,5*SECOND,0)==AIOS_OK && guest_over(&r,h).cause==AIOS_CAUSE_COMPLETED);
    now=rig_class(&r.g,AIOS_MEMORY_ALL);CHECK(now.reserved==before.reserved && now.committed==before.committed);
    /* Beyond it: the kernel ends the workload, and nothing else; its neighbour does not notice. */
    aios_workload other=guest_running(&r,NULL,"echo",NULL);
    aios_workload_spec s=guest_spec();s.ceiling_bytes=32*MIB;
    CHECK(guest_start(&r,&s,guest_launch("eat","64",1),&h)==AIOS_OK);
    q=guest_over(&r,h);
    if(q.cause!=AIOS_CAUSE_MEMORY)fprintf(stderr,"cause %u end %u code %d kills %u peak %lu\n",q.cause,q.end,q.code,q.memory_kills,(unsigned long)q.peak_bytes);
    CHECK(q.state==AIOS_WORKLOAD_FAILED && q.cause==AIOS_CAUSE_MEMORY && q.code==SIGKILL && q.memory_kills>=1 && q.peak_bytes<=32*MIB);
    CHECK(guest_look(&r,other).state==AIOS_WORKLOAD_RUNNING);
    CHECK(aios_workload_terminate(T,other)==AIOS_OK && guest_over(&r,other).cause==AIOS_CAUSE_TERMINATED);
    /* It raises its own limit: noticed by the next measurement, and the end of it. */
    h=guest_running(&r,NULL,"raise-limit",NULL);
    CHECK(!strncmp(guest_said(&r,h,0),"raised\n",7));
    q=guest_over(&r,h);
    CHECK(q.state==AIOS_WORKLOAD_FAILED && q.cause==AIOS_CAUSE_NOT_STARTED && q.end==AIOS_END_SIGNAL && q.code==SIGKILL);
}
/* The soft limit is counted while a program grows past it, ends nothing, and can be lifted. */
static void test_soft_limit(void) {
    aios_workload h=guest_running(&r,NULL,"swell","48");
    CHECK(aios_workload_set_soft_limit(T,h,8*MIB)==AIOS_OK);
    aios_workload_usage u;uint64_t until=rig_real_ns()+30*SECOND;
    do {guest_step(&r,h);MUST(aios_workload_get_usage(T,h,&u)==AIOS_OK);} while((u.soft_limit_bytes!=8*MIB || !u.soft_events) && rig_real_ns()<until);
    printf("soft limit: reached %lu times, hard %lu, stalled %u.%02u %%\n",(unsigned long)u.soft_events,(unsigned long)u.hard_events,u.stall_some_x100/100,u.stall_some_x100%100);
    CHECK(u.soft_limit_bytes==8*MIB && u.soft_events && !u.oom_events && guest_look(&r,h).state==AIOS_WORKLOAD_RUNNING);
    CHECK(aios_workload_set_soft_limit(T,h,UINT64_MAX)==AIOS_OK);
    until=rig_real_ns()+30*SECOND;aios_workload_snapshot q;
    do {guest_step(&r,h);q=guest_look(&r,h);MUST(aios_workload_get_usage(T,h,&u)==AIOS_OK);} while((q.current_bytes<48*MIB || u.soft_limit_bytes!=UINT64_MAX) && rig_real_ns()<until);
    CHECK(q.current_bytes>=48*MIB && u.soft_limit_bytes==UINT64_MAX);
    CHECK(aios_workload_terminate(T,h)==AIOS_OK && guest_over(&r,h).cause==AIOS_CAUSE_TERMINATED);
}
/* A program that grows while it is measured: its present is never above its peak. */
static void test_consistent(void) {
    unsigned looked=0,wrong=0;
    for(int i=0;i<20;i++) {
        aios_workload h=guest_running(&r,NULL,"eat","48");
        aios_workload_snapshot q;uint64_t last=0;
        do {
            guest_step(&r,h);q=guest_look(&r,h);
            if(q.measured_ns!=last){last=q.measured_ns;looked++;wrong+=q.peak_bytes<q.current_bytes;}
        } while(q.current_bytes<48*MIB);
        CHECK(aios_workload_terminate(T,h)==AIOS_OK);guest_over(&r,h);
    }
    printf("measured while growing: %u, of them with a peak below the present: %u\n",looked,wrong);
    CHECK(!wrong);
}
static void test_processes(void) {
    /* 7 at most, and what it leaves behind, in its session and out of it, is ended with it. */
    aios_workload_spec s=guest_spec();s.tasks=7;
    aios_workload h=guest_running(&r,&s,"fork","20");
    CHECK(!strncmp(guest_said(&r,h,0),"made=6\n",7));
    aios_workload_snapshot q;
    do {guest_step(&r,h);q=guest_look(&r,h);} while(q.tasks!=7);
    char leaf[300];CHECK(groups(leaf,sizeof(leaf))==1);
    char path[700],text[400]="";long pid[8];int n=0;
    snprintf(path,sizeof(path),"%s/%s/cgroup.procs",group,leaf);
    FILE *f=fopen(path,"r");MUST(f);while(n<8 && fgets(text,sizeof(text),f))pid[n++]=strtol(text,NULL,10);
    fclose(f);CHECK(n==7);
    CHECK(aios_workload_drain(T,h,5*SECOND,0)==AIOS_OK);
    q=guest_over(&r,h);CHECK(q.cause==AIOS_CAUSE_COMPLETED);           /* it itself has ended well */
    for(int i=0;i<n;i++)AWAIT(kill((pid_t)pid[i],0)!=0 && errno==ESRCH);     /* the system collects them */
    CHECK(groups(NULL,0)==0);
    /* The same when it is killed. */
    h=guest_running(&r,&s,"fork","5");
    CHECK(aios_workload_terminate(T,h)==AIOS_OK && guest_over(&r,h).cause==AIOS_CAUSE_TERMINATED && groups(NULL,0)==0);
}
static uint64_t ticks(aios_workload h){return guest_look(&r,h).output_bytes[0]/2;}
static uint64_t in(aios_workload h,uint64_t ns) {
    uint64_t from=ticks(h),until=rig_real_ns()+ns;
    while(rig_real_ns()<until)guest_step(&r,h);
    return ticks(h)-from;
}
/* Losing the entitlement does not stop a process. Freezing it does. Both are seen here in
   the milliseconds of processor time that it says it has got. */
static void test_enforcement(void) {
    aios_workload h=guest_running(&r,NULL,"spin","1000000");
    rig_sample(&r.g,1,2048*MIB,AIOS_PRESSURE_NORMAL);
    CHECK(guest_look(&r,h).may_dispatch);
    rig_sample(&r.g,1,2048*MIB,AIOS_PRESSURE_CRITICAL);
    CHECK(!guest_look(&r,h).may_dispatch && !guest_look(&r,h).may_admit);
    CHECK(aios_workload_send(T,h,0,"x",1,SECOND)==AIOS_REFUSED);
    uint64_t denied=in(h,300000000);
    CHECK(denied>20);                                                   /* it goes on */
    CHECK(aios_workload_freeze(T,h,1)==AIOS_OK && guest_look(&r,h).frozen);
    (void)in(h,100000000);                                              /* what was in the pipe */
    uint64_t frozen=in(h,300000000);
    CHECK(frozen==0);
    CHECK(aios_workload_freeze(T,h,0)==AIOS_OK);
    uint64_t again=in(h,300000000);
    CHECK(again>20);
    printf("ticks in 300 ms: without entitlement %lu, frozen %lu, thawed %lu\n",(unsigned long)denied,(unsigned long)frozen,(unsigned long)again);
    /* A frozen one can be ended, by force and politely. */
    CHECK(aios_workload_freeze(T,h,1)==AIOS_OK && aios_workload_terminate(T,h)==AIOS_OK);
    CHECK(guest_over(&r,h).cause==AIOS_CAUSE_TERMINATED);
    rig_sample(&r.g,2,2048*MIB,AIOS_PRESSURE_NORMAL);rig_sample(&r.g,2,2048*MIB,AIOS_PRESSURE_NORMAL);
    aios_workload_spec s=guest_spec();s.stop=AIOS_STOP_BY_SIGNAL;
    h=guest_running(&r,&s,"echo",NULL);
    CHECK(aios_workload_freeze(T,h,1)==AIOS_OK && aios_workload_drain(T,h,5*SECOND,0)==AIOS_OK && guest_over(&r,h).cause==AIOS_CAUSE_STOPPED);
    /* A tenth of a processor. */
    aios_launch l=*guest_launch("spin","1000000",1);l.cpu_milli=100;
    s=guest_spec();
    int rc=guest_start(&r,&s,&l,&h);
    if(rc!=AIOS_OK) {                                                   /* no cpu controller here */
        CHECK(stats().failed_step==AIOS_LAUNCH_LIMITS);
        printf("processor time: NOT_RUN, the cpu controller is not delegated\n");
        guest_over(&r,h);
        return;
    }
    guest_until(&r,h,AIOS_WORKLOAD_RUNNING);
    uint64_t slow=in(h,SECOND);
    printf("ticks in 1000 ms with a tenth of a processor: %lu\n",(unsigned long)slow);
    CHECK(slow>=50 && slow<=150);
    CHECK(aios_workload_terminate(T,h)==AIOS_OK);guest_over(&r,h);
}
static void test_groups(void) {
    /* A name that is taken, as by a program that was killed before: passed over. */
    aios_workload h=guest_running(&r,NULL,"echo",NULL);
    char leaf[300],path[700];CHECK(groups(leaf,sizeof(leaf))==1);
    char *dash=strrchr(leaf,'-');MUST(dash);
    snprintf(path,sizeof(path),"%s/%.*s-%lu",group,(int)(dash-leaf),leaf,strtoul(dash+1,NULL,10)+1);
    CHECK(mkdir(path,0755)==0);
    aios_workload x=guest_running(&r,NULL,"echo",NULL);
    CHECK(groups(NULL,0)==3 && stats().groups==2);
    CHECK(aios_workload_terminate(T,h)==AIOS_OK && aios_workload_terminate(T,x)==AIOS_OK);guest_over(&r,h);guest_over(&r,x);
    CHECK(rmdir(path)==0 && groups(NULL,0)==0);
    /* No more groups are allowed here: it does not start without one. */
    snprintf(path,sizeof(path),"%s/cgroup.max.descendants",group);
    int f=open(path,O_WRONLY|O_CLOEXEC);CHECK(f>=0 && write(f,"0",1)==1);
    aios_workload_spec s=guest_spec();uint64_t started=stats().started;
    CHECK(guest_start(&r,&s,guest_launch("echo",NULL,1),&h)!=AIOS_OK && stats().failed_step==AIOS_LAUNCH_GROUP && stats().started==started);
    aios_workload_snapshot q=guest_over(&r,h);CHECK(q.cause==AIOS_CAUSE_NOT_STARTED && q.code==EAGAIN);
    CHECK(write(f,"max",3)==3);close(f);
    /* A limit that the kernel does not take. */
    s.tasks=UINT32_MAX;
    CHECK(guest_start(&r,&s,guest_launch("echo",NULL,1),&h)!=AIOS_OK && stats().failed_step==AIOS_LAUNCH_LIMITS && stats().started==started);
    guest_over(&r,h);CHECK(groups(NULL,0)==0 && stats().groups==0);
}
int main(void) {
    group=getenv("AIOS_GROUP");
    if(!group){printf("SUITE=process_contained RESULT=SKIPPED no delegated control group (AIOS_GROUP)\n");return 77;}
    uint32_t fds=open_descriptors();
    CHECK(groups(NULL,0)==0);
    rig_processes_open(&r,group,4,2);
    test_placement();test_memory();test_soft_limit();test_consistent();test_processes();test_enforcement();test_groups();
    CHECK(children()==0 && groups(NULL,0)==0);
    rig_processes_shut(&r);
    CHECK(open_descriptors()==fds);
    SUITE_END("process_contained");
    return 0;
}
