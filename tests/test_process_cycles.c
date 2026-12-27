/* A thousand processes one after the other and eight hundred from several threads: every one
   ends as it should, and afterwards descriptors, children, memory of this program and the
   accounts are what they were. With AIOS_GROUP they are contained. */
#define _GNU_SOURCE
#include "support/aios_test.h"
#include "support/process_rig.h"
#include <malloc.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>

static process_rig r;
static size_t in_use(void){return mallinfo2().uordblks;}
static uint64_t resident(void) {
    unsigned long long pages=0;FILE *f=fopen("/proc/self/statm","r");
    MUST(f && fscanf(f,"%*u %llu",&pages)==1);fclose(f);
    return pages*(uint64_t)sysconf(_SC_PAGESIZE);
}
static void one(unsigned i) {
    static const struct {const char *what,*number;uint32_t cause;} kinds[]={{"echo",NULL,AIOS_CAUSE_COMPLETED},{"exit","3",AIOS_CAUSE_EXIT_CODE},
        {"stubborn",NULL,AIOS_CAUSE_TERMINATED},{"echo",NULL,AIOS_CAUSE_TERMINATED},{"raise","6",AIOS_CAUSE_SIGNAL}};
    unsigned k=i%5;
    aios_workload_spec s=guest_spec();aios_workload h;
    if(k==1 || k==4){s.ready=AIOS_READY_AT_ONCE;s.ready_line=NULL;}
    const char *arguments[]={"guest",kinds[k].what,kinds[k].number,NULL};
    aios_launch l;memset(&l,0,sizeof(l));
    l.program=guest();l.arguments=arguments;l.links=1;l.link[0].input=3;l.link[0].output=4;l.flags=AIOS_LAUNCH_OUTLIVES_THREAD;
    MUST(guest_start(&r,&s,&l,&h)==AIOS_OK);
    int asked=0;
    for(;;) {
        aios_workload_snapshot q=guest_look(&r,h);
        if(q.state>=AIOS_WORKLOAD_ENDED) {
            if(q.cause!=kinds[k].cause)fprintf(stderr,"%s: cause %u end %u code %d\n",kinds[k].what,q.cause,q.end,q.code);
            MUST(q.cause==kinds[k].cause && aios_workload_retire(r.t,h)==AIOS_OK && aios_workload_retire(r.t,h)==AIOS_STALE);
            return;
        }
        if(q.state==AIOS_WORKLOAD_RUNNING && !asked) {
            if(k==0){asked=1;MUST(aios_workload_drain(r.t,h,UINT64_C(10000000000),0)==AIOS_OK);}
            else if(k==2 || k==3){asked=1;MUST(aios_workload_terminate(r.t,h)==AIOS_OK);}
        }
        uint64_t next;int rc=aios_workload_step(r.t,h,&next);
        MUST(rc==AIOS_OK || rc==AIOS_BUSY);
        if(next && next!=UINT64_MAX)(void)aios_processes_wait(r.p,next<2000000?next:2000000);
    }
}
static void *several(void *n){for(unsigned i=0;i<200;i++)one(i+(unsigned)(uintptr_t)n);return NULL;}
int main(void) {
    const char *group=getenv("AIOS_GROUP");
    rig_processes_open(&r,group,8,4);
    for(unsigned i=0;i<20;i++)one(i);          /* the C library's own first allocations */
    uint32_t fds=open_descriptors();size_t heap=in_use();uint64_t memory=resident();
    aios_ledger_class before=rig_class(&r.g,AIOS_MEMORY_ALL);
    for(unsigned i=0;i<1000;i++)one(i);
    aios_processes_stats p;CHECK(aios_processes_get_stats(r.p,&p)==AIOS_OK);
    CHECK(p.started==1020 && p.collected==1020 && p.cleared==1020 && !p.failed && !p.held && !p.children && !p.groups && p.peak_children==1);
    CHECK(open_descriptors()==fds && children()==0);
    pthread_t t[4];
    for(unsigned i=0;i<4;i++)CHECK(pthread_create(&t[i],NULL,several,(void*)(uintptr_t)i)==0);
    for(int i=0;i<4;i++)CHECK(pthread_join(t[i],NULL)==0);
    CHECK(aios_processes_get_stats(r.p,&p)==AIOS_OK && p.started==1820 && p.cleared==1820 && !p.failed && !p.held && p.peak_children<=4);
    CHECK(open_descriptors()==fds && children()==0);
    aios_ledger_class now=rig_class(&r.g,AIOS_MEMORY_ALL);
    CHECK(now.reserved==before.reserved && now.committed==before.committed);
    aios_workloads_stats s;CHECK(aios_workloads_get_stats(r.t,&s)==AIOS_OK && s.retirements==1820 && s.kills>=600 && !s.registered && !s.adapter_errors);
    printf("processes=1820 contained=%d descriptors_before=%u after=%u peak_of_adapter=%u children_after=%u heap_growth=%ld resident_growth=%ld\n",group!=NULL,
        fds,open_descriptors(),p.peak_descriptors,children(),(long)in_use()-(long)heap,(long)resident()-(long)memory);
    CHECK(in_use()<=heap+65536);               /* threads leave their caches */
    rig_processes_shut(&r);
    SUITE_END("process_cycles");
    return 0;
}
