/* One program of another kind under the limits and the accounts of a runtime:
 *
 *     aios_example_supervise MIB PROGRAM [ARGUMENT...]
 *
 * PROGRAM is an absolute path. It gets no environment, no input and at most MIB megabytes,
 * which AIOS keeps free for it. With a control group of its own the kernel enforces that:
 *
 *     aios-run --delegate -- ./aios_example_supervise 64 /usr/bin/sort --version
 *
 * Without one (AIOS_GROUP is not set) nothing does, and it says so. "aiosctl workloads"
 * shows it while it runs. Build target: aios_example_supervise. docs/managed-workloads.md. */
#define _POSIX_C_SOURCE 200809L
#include "aios/instance.h"
#include "aios/process.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SECOND UINT64_C(1000000000)
#define MIB (UINT64_C(1)<<20)
#define TRY(call) do { \
    int rc_=(call); \
    if(rc_!=AIOS_OK){fprintf(stderr,"%s: status %d\n",#call,rc_);return 1;} \
} while(0)
static volatile sig_atomic_t stop;
static void asked(int signal){(void)signal;stop=1;}

int main(int argc,char **argv) {
    char *end="";
    const uint64_t most=argc>2?strtoull(argv[1],&end,10):0;
    if(!most || most>1048576 || *end || argv[2][0]!='/'){fprintf(stderr,"usage: aios_example_supervise MIB PROGRAM [ARGUMENT...]\n");return 2;}
    sigaction(SIGINT,&(struct sigaction){.sa_handler=asked},NULL);
    sigaction(SIGTERM,&(struct sigaction){.sa_handler=asked},NULL);

    /* A runtime with everything it governs, the adapter for processes, and the table that
       brings them together. */
    aios_profile profile;aios_instance *instance;aios_instance_parts part;
    aios_profile_defaults(&profile);
    snprintf(profile.name,sizeof(profile.name),"supervise");
    TRY(aios_instance_open(&profile,&instance));
    TRY(aios_instance_get(instance,&part));
    TRY(aios_instance_wait(instance,10*SECOND));
    const char *group=getenv("AIOS_GROUP");
    aios_processes *processes;aios_workload_adapter adapter;aios_workloads *table;aios_workloads_config config;
    TRY(aios_processes_create(&(aios_processes_config){.capacity=1,.group=group,.containment=group?AIOS_CONTAIN_REQUIRED:AIOS_CONTAIN_NONE,
        .flags=geteuid()==0?AIOS_PROCESSES_AS_ROOT:0},&processes));
    TRY(aios_processes_adapter(processes,&adapter));
    aios_workloads_defaults(&config);config.capacity=1;
    TRY(aios_workloads_create(part.platform,&config,&adapter,part.authority,&table));
    if(!group)fprintf(stderr,"without a control group: no limit is enforced\n");

    /* A place, then memory that is kept free, then a process. */
    aios_workload w;aios_workload_spec spec;memset(&spec,0,sizeof(spec));
    spec.name="program";spec.reserve_bytes=most*MIB;
    spec.ready=AIOS_READY_AT_ONCE;spec.ready_ns=10*SECOND;spec.stop=AIOS_STOP_BY_SIGNAL;
    TRY(aios_workload_register(table,&spec,&w));
    int rc=aios_workload_admit(table,w);
    if(rc!=AIOS_OK){fprintf(stderr,"no room for %llu MiB now (%d)\n",(unsigned long long)most,rc);return 1;}
    rc=aios_workload_start(table,w,&(aios_launch){.program=argv[2],.arguments=(const char *const *)argv+2});

    /* Rounds until it is over: whatever has happened wakes this thread. */
    aios_workload_snapshot now;static char text[4096];uint64_t shown[2]={0,0};
    for(;;) {
        uint64_t next;
        if(stop==1){(void)aios_workload_drain(table,w,5*SECOND,1);stop=2;}
        TRY(aios_workload_step(table,w,&next));
        TRY(aios_workload_get_snapshot(table,w,&now));
        for(uint32_t k=0;k<2;k++) {
            uint32_t n;
            TRY(aios_workload_output(table,w,k,text,sizeof(text),&n));
            uint64_t fresh=now.output_bytes[k]-shown[k];
            if(fresh>n)fresh=n;                                    /* the rest was too fast */
            fwrite(text+n-fresh,1,(size_t)fresh,k?stderr:stdout);shown[k]=now.output_bytes[k];
        }
        if(now.state>=AIOS_WORKLOAD_ENDED)break;
        if(next)(void)aios_processes_wait(processes,next<SECOND?next:SECOND);
    }
    static const char *const cause[]={"","it has ended","it was asked to end","","its exit status","a signal","its memory limit","it could not be started",
        "","it did not end in time","unknown reasons"};
    fflush(stdout);
    fprintf(stderr,"over because of %s (%d)",cause[now.cause]?cause[now.cause]:"",(int)now.code);
    if(now.known&AIOS_WORKLOAD_KNOWS_PEAK)fprintf(stderr,"; at most %.1f of %.1f MiB in use",(double)now.peak_bytes/(double)MIB,(double)now.ceiling_bytes/(double)MIB);
    fprintf(stderr,"; %.1f MiB given back\n",(double)now.reclaimed_bytes/(double)MIB);

    TRY(aios_workload_retire(table,w));
    TRY(aios_workloads_destroy(table));
    TRY(aios_processes_destroy(processes));
    while((rc=aios_instance_close(instance,1))==AIOS_BUSY){}
    TRY(rc);
    return now.cause==AIOS_CAUSE_COMPLETED?0:1;
}
