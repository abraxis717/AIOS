/* What a runtime profile does on this machine: profiles FILE.json...
 *
 * Every profile in a process of its own, through aios_instance_open_tuned:
 *   idle        processor time and wakeups of an instance that has nothing to do
 *   sparse      requests of 5 us, one every millisecond: time from submission to completion
 *   dense       the same, the next one 100 us after the last
 *   many        as many requests of 20 us as its queue takes, for a second
 *   memory      proportional share of the process, while idle and after the work */
#include "bench.h"
#include "aios/instance.h"
#include "aios/control.h"
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

static int spin(void *user,aios_lane_view *l){uint64_t end=ns()+*(const uint64_t*)user;while(ns()<end){}l->operations=1;return AIOS_TASK_DONE;}
static double pss(void) {
    char line[256];double kib=0;FILE *f=fopen("/proc/self/smaps_rollup","r");MUST(f);
    while(fgets(line,sizeof(line),f))if(sscanf(line,"Pss: %lf",&kib)==1)break;
    fclose(f);return kib;
}
static uint64_t switches(void){struct rusage u;MUST(getrusage(RUSAGE_SELF,&u)==0);return (uint64_t)(u.ru_nvcsw+u.ru_nivcsw);}
static void profile(const char *file) {
    aios_profile p;aios_tuning t;char error[200];aios_instance *i;aios_instance_parts a;
    aios_profile_defaults(&p);aios_tuning_defaults(&t);
    if(aios_profile_load_tuned(file,&p,&t,error,sizeof(error))!=AIOS_OK){fprintf(stderr,"%s\n",error);exit(1);}
    p.diagnostics=0;
    OK(aios_instance_open_tuned(&p,&t,&i));OK(aios_instance_wait(i,UINT64_C(20000000000)));OK(aios_instance_get(i,&a));
    aios_drone who[8];uint32_t n=p.contexts<8?p.contexts:8;
    for(uint32_t k=0;k<n;k++){aios_context_config c={4096};OK(aios_context_admit(a.authority,&c,&who[k]));}
    pause_ns(UINT64_C(1500000000));
    uint64_t wall=ns(),cpu=cpu_ns(),sw=switches();
    pause_ns(UINT64_C(4000000000));
    double s=(double)(ns()-wall)/1e9;
    metric(p.name,"idle_cpu_ppm",(double)(cpu_ns()-cpu)/s/1000);metric(p.name,"idle_switches_per_second",(double)(switches()-sw)/s);metric(p.name,"idle_pss_kib",pss());
    static uint64_t took[2000];uint64_t grain=5000;aios_request_spec r;memset(&r,0,sizeof(r));r.run=spin;r.user=&grain;r.width=1;
    for(int dense=0;dense<2;dense++) {
        char name[64];(void)snprintf(name,sizeof(name),"%s.%s",p.name,dense?"dense":"sparse");
        cpu=cpu_ns();
        for(int k=0;k<2000;k++) {
            aios_request id;aios_completion c;r.context=who[(uint32_t)k%n];
            uint64_t from=ns();OK(aios_async_submit(a.async,&r,&id));OK(aios_async_wait(a.async,id,AIOS_WAIT_FOREVER,&c));took[k]=ns()-from;
            MUST(c.outcome==AIOS_TASK_COMPLETED);
            pause_ns(dense?50000:940000);    /* and what the kernel adds */
        }
        metric(name,"cpu_us",(double)(cpu_ns()-cpu)/2000/1000);
        qsort(took,2000,sizeof(*took),bench_order);
        metric(name,"p50_us",(double)took[1000]/1e3);metric(name,"p99_us",(double)took[1980]/1e3);
    }
    grain=20000;uint64_t done=0,open=0,b=ns(),end=b+1000000000;cpu=cpu_ns();
    while(ns()<end || open) {
        aios_completion c[64];uint32_t got=0;aios_request id;
        while(ns()<end) {
            r.context=who[(done+open)%n];int rc=aios_async_submit(a.async,&r,&id);
            if(rc!=AIOS_OK){MUST(rc==AIOS_BUSY);break;}
            open++;
        }
        int rc=aios_async_take(a.async,c,64,100000000,&got);MUST(rc==AIOS_OK || rc==AIOS_BUSY);
        done+=got;open-=got;
    }
    double w=(double)(ns()-b)/1e9;
    aios_control_stats cs;OK(aios_control_get_stats(a.control,&cs));
    metric(p.name,"many_lanes",cs.lanes);metric(p.name,"contractions",(double)cs.contractions);
    metric(p.name,"many_per_second",(double)done/w);metric(p.name,"many_processors",(double)(cpu_ns()-cpu)/1e9/w);
    pause_ns(UINT64_C(2000000000));metric(p.name,"after_pss_kib",pss());
    for(uint32_t k=0;k<n;k++)OK(aios_context_retire(a.authority,who[k]));
    OK(aios_instance_close(i,0));
}
int main(int argc,char **argv) {
    if(argc<2){fputs("profiles FILE.json...\n",stderr);return 2;}
    for(int i=1;i<argc;i++) {
        fflush(stdout);pid_t child=fork();MUST(child>=0);
        if(!child){profile(argv[i]);return 0;}
        int status;MUST(waitpid(child,&status,0)==child && !status);
    }
    return 0;
}
