/* What supervision of programs costs: the table, which is bookkeeping, and the adapter for
 * Linux with real processes that do as good as nothing.
 *
 *     aios_workloads GUEST [CYCLES]
 *
 * GUEST is tests/fixtures/workload_guest.c. With AIOS_GROUP every process has a control group
 * of its own, without it none has; the first line says which. "M name value" lines as those of
 * aios_bench; p50 to max include two clock reads. Names with "table" need no operating system,
 * the others are mostly the kernel's work and the guest's. */
#include "bench.h"
#include "aios/process.h"
#include <dirent.h>
#include <malloc.h>
#include <unistd.h>

#define CALLS 50000u
#define TRIPS 20000u
#define SECOND UINT64_C(1000000000)
static uint64_t v[8][CALLS];
static bench b;
static aios_processes *processes;static aios_workloads *table;
static aios_workload_adapter real;static uint64_t over_at;
static const char *guest,*group;
#define TIME(at,call) do {uint64_t t_=ns();call;(at)=ns()-t_;} while(0)

/* The adapter, with a note of when the end of a process has been seen. */
static int watched(void *c,void *process,int measure,aios_workload_observation *o) {
    int rc=real.observe(c,process,measure,o);
    if(rc==AIOS_OK && o->state==AIOS_PROCESS_OVER && !over_at)over_at=ns();
    return rc;
}
static uint32_t descriptors(void) {
    uint32_t n=0;DIR *d=opendir("/proc/self/fd");MUST(d);
    for(struct dirent *e;(e=readdir(d));)n+=e->d_name[0]!='.';
    closedir(d);return n-1;
}
static void entitle(void){for(int i=0;i<2;i++)(void)bench_sample(&b,8,BENCH_AVAILABLE,AIOS_PRESSURE_NORMAL);}
static void table_open(uint32_t capacity,uint32_t links) {
    const aios_processes_config p={capacity,group?AIOS_CONTAIN_REQUIRED:AIOS_CONTAIN_NONE,group,0,geteuid()?0:AIOS_PROCESSES_AS_ROOT,{0,0}};
    OK(aios_processes_create(&p,&processes));OK(aios_processes_adapter_sized(processes,&real,sizeof(real)));
    aios_workload_adapter a=real;a.observe=watched;
    aios_workloads_config t;aios_workloads_defaults(&t);t.capacity=capacity;t.links=links;
    OK(aios_workloads_create(&b.platform,&t,&a,b.authority,&table));
}
static void table_close(void){OK(aios_workloads_destroy(table));OK(aios_processes_destroy(processes));}
/* Bytes of the table and of the adapter, for one place more or less. */
static void footprint(uint32_t links) {
    uint64_t t[2],p[2];char name[32];
    for(uint32_t i=0;i<2;i++) {
        aios_workloads_stats s;aios_processes_stats q;
        table_open(i+1,links);
        OK(aios_workloads_get_stats(table,&s));OK(aios_processes_get_stats(processes,&q));
        t[i]=s.overhead_bytes;p[i]=q.bytes;
        table_close();
    }
    snprintf(name,sizeof(name),"footprint_%u_links",links);
    metric(name,"table_fixed_bytes",(double)(2*t[0]-t[1]));metric(name,"adapter_fixed_bytes",(double)(2*p[0]-p[1]));
    metric(name,"table_place_bytes",(double)(t[1]-t[0]));metric(name,"adapter_place_bytes",(double)(p[1]-p[0]));
}
static aios_workload_spec spec(uint32_t links) {
    aios_workload_spec s;memset(&s,0,sizeof(s));
    s.name="bench";s.reserve_bytes=64*MIB;s.links=links;
    for(uint32_t i=0;i<links;i++)s.link[i]=(aios_link_config){1,4092,0};
    s.ready=AIOS_READY_LINE;s.ready_line="READY";s.ready_ns=30*SECOND;s.stop=AIOS_STOP_BY_INPUT;
    return s;
}
static uint32_t state(aios_workload w){aios_workload_snapshot q;OK(aios_workload_get_snapshot(table,w,&q));return q.state;}
/* As an application does it: a round, and then sleep until there is news. */
static void until(aios_workload w,uint32_t wanted) {
    const uint64_t limit=ns()+30*SECOND;
    for(;;) {
        uint64_t next;
        OK(aios_workload_step(table,w,&next));
        uint32_t now=state(w);
        if(now==wanted)return;
        MUST(now<AIOS_WORKLOAD_ENDED && ns()<limit);
        if(next)(void)aios_processes_wait(processes,next<SECOND?next:SECOND);
    }
}
static int launch(aios_workload w,uint32_t links) {
    static const char *const arguments[]={"guest","echo",NULL};
    aios_launch l;memset(&l,0,sizeof(l));
    l.program=guest;l.arguments=arguments;l.links=links;
    for(int i=0;i<2;i++){l.link[i].input=3+2*i;l.link[i].output=4+2*i;}
    return aios_workload_start(table,w,&l);
}
static void calls(void) {
    aios_workload w,first;aios_workload_spec s=spec(1);aios_workload_snapshot q;aios_workloads_stats all;
    table_open(8,1);
    for(uint32_t i=0;i<CALLS;i++) {
        TIME(v[0][i],OK(aios_workload_register(table,&s,&w)));TIME(v[1][i],OK(aios_workload_admit(table,w)));
        TIME(v[2][i],OK(aios_workload_get_snapshot(table,w,&q)));TIME(v[3][i],OK(aios_workload_retire(table,w)));
    }
    distribution("table_register",v[0],CALLS);distribution("table_admission",v[1],CALLS);
    distribution("table_snapshot",v[2],CALLS);distribution("table_retire",v[3],CALLS);
    OK(aios_workload_register(table,&s,&first));OK(aios_workload_admit(table,first));OK(launch(first,1));until(first,AIOS_WORKLOAD_RUNNING);
    for(uint32_t i=0;i<CALLS;i++)TIME(v[0][i],OK(aios_workload_get_snapshot(table,first,&q)));
    distribution("snapshot_running",v[0],CALLS);
    OK(aios_workloads_get_stats(table,&all));
    metric("table","transitions",(double)all.transitions);
    OK(aios_workload_terminate(table,first));until(first,AIOS_WORKLOAD_ENDED);OK(aios_workload_retire(table,first));
    table_close();
}
static void trips(uint32_t bytes,const char *name) {
    static char out[4092],in[4092];uint32_t n;
    aios_workload w;aios_workload_spec s=spec(1);
    table_open(1,1);
    OK(aios_workload_register(table,&s,&w));OK(aios_workload_admit(table,w));OK(launch(w,1));until(w,AIOS_WORKLOAD_RUNNING);entitle();
    memset(out,'x',sizeof(out));
    for(uint32_t i=0;i<TRIPS;i++) {
        uint64_t began=ns();int rc;
        OK(aios_workload_send(table,w,0,out,bytes,30*SECOND));
        while((rc=aios_workload_receive(table,w,0,in,sizeof(in),&n))==AIOS_BUSY) {
            uint64_t next;OK(aios_workload_step(table,w,&next));
            if(next)(void)aios_processes_wait(processes,next<SECOND?next:SECOND);
        }
        v[0][i]=ns()-began;
        MUST(rc==AIOS_OK && n==bytes && in[bytes-1]=='x');
    }
    distribution(name,v[0],TRIPS);
    OK(aios_workload_drain(table,w,30*SECOND,0));until(w,AIOS_WORKLOAD_ENDED);OK(aios_workload_retire(table,w));
    table_close();
}
static void lives(uint32_t cycles) {
    aios_workload w;aios_workload_spec s=spec(2);uint32_t before,most=0;
    table_open(8,2);
    before=descriptors();
    aios_ledger_class was,now;OK(aios_ledger_get_class(b.ledger,AIOS_MEMORY_ALL,&was));
    for(uint32_t i=0;i<cycles;i++) {
        OK(aios_workload_register(table,&s,&w));
        TIME(v[0][i],OK(aios_workload_admit(table,w)));
        uint64_t began=ns();
        OK(launch(w,2));v[1][i]=ns()-began;
        until(w,AIOS_WORKLOAD_RUNNING);v[2][i]=ns()-began;
        uint32_t open=descriptors();if(open>most)most=open;
        over_at=0;began=ns();
        OK(aios_workload_drain(table,w,30*SECOND,0));until(w,AIOS_WORKLOAD_ENDED);
        v[3][i]=over_at-began;v[4][i]=ns()-over_at;
        OK(aios_workload_retire(table,w));
    }
    distribution("admission",v[0],cycles);distribution("start_call",v[1],cycles);distribution("start_until_ready",v[2],cycles);
    distribution("shutdown",v[3],cycles);distribution("reclamation",v[4],cycles);
    for(uint32_t i=0;i<cycles;i++) {
        OK(aios_workload_register(table,&s,&w));OK(aios_workload_admit(table,w));OK(launch(w,2));until(w,AIOS_WORKLOAD_RUNNING);
        over_at=0;uint64_t began=ns();
        OK(aios_workload_terminate(table,w));until(w,AIOS_WORKLOAD_ENDED);
        v[0][i]=ns()-began;
        OK(aios_workload_retire(table,w));
    }
    distribution("kill_until_reclaimed",v[0],cycles);
    aios_processes_stats p;OK(aios_processes_get_stats(processes,&p));
    OK(aios_ledger_get_class(b.ledger,AIOS_MEMORY_ALL,&now));
    metric("cycles","processes",(double)p.started);metric("cycles","collected",(double)p.collected);metric("cycles","children_after",p.children);
    metric("cycles","peak_children",p.peak_children);metric("cycles","groups_after",p.groups);
    metric("cycles","descriptors_before",before);metric("cycles","descriptors_with_one",most);metric("cycles","descriptors_after",descriptors());
    metric("cycles","reserved_before",(double)was.reserved);metric("cycles","reserved_after",(double)now.reserved);
    metric("cycles","committed_before",(double)was.committed);metric("cycles","committed_after",(double)now.committed);
    /* Eight at a time: what each adds here, and what it is itself. */
    size_t heap=mallinfo2().uordblks;aios_workload all[8];aios_workload_snapshot q;
    for(int i=0;i<8;i++){OK(aios_workload_register(table,&s,&all[i]));OK(aios_workload_admit(table,all[i]));}
    metric("active","heap_of_registered",(double)(mallinfo2().uordblks-heap)/8);
    for(int i=0;i<8;i++){OK(launch(all[i],2));until(all[i],AIOS_WORKLOAD_RUNNING);}
    metric("active","heap_of_started",(double)(mallinfo2().uordblks-heap)/8);
    metric("active","descriptors_each",(double)(descriptors()-before)/8);
    pause_ns(SECOND/5);OK(aios_workload_step(table,all[0],NULL));OK(aios_workload_get_snapshot(table,all[0],&q));
    if(q.known&AIOS_WORKLOAD_KNOWS_RESIDENT)metric("active","guest_resident_bytes",(double)q.resident_bytes);
    if(q.known&AIOS_WORKLOAD_KNOWS_CURRENT)metric("active","guest_group_bytes",(double)q.current_bytes);
    if(q.known&AIOS_WORKLOAD_KNOWS_PEAK)metric("active","guest_group_peak_bytes",(double)q.peak_bytes);
    for(int i=0;i<8;i++)OK(aios_workload_terminate(table,all[i]));
    for(int i=0;i<8;i++){until(all[i],AIOS_WORKLOAD_ENDED);OK(aios_workload_retire(table,all[i]));}
    table_close();
}
int main(int argc,char **argv) {
    const uint32_t cycles=argc>2?(uint32_t)strtoul(argv[2],NULL,10):500;
    if(argc<2 || argv[1][0]!='/' || !cycles || cycles>CALLS){fprintf(stderr,"usage: aios_workloads /path/to/workload_guest [CYCLES]\n");return 2;}
    guest=argv[1];group=getenv("AIOS_GROUP");
    printf("containment: %s\n",group?group:"none");
    bench_open(&b,&(bench_config){.lanes=8,.contexts=16});
    footprint(1);footprint(2);
    calls();trips(64,"round_trip_64");trips(4092,"round_trip_4092");lives(cycles);
    bench_close(&b);
    return 0;
}
