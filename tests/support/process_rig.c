#define _GNU_SOURCE
#include "process_rig.h"
#include "aios_test.h"
#include <dirent.h>
#include <string.h>
#include <unistd.h>

#ifndef AIOS_GUEST
#define AIOS_GUEST ""
#endif
const char *guest(void){const char *s=getenv("AIOS_GUEST");return s?s:AIOS_GUEST;}
void rig_processes_open(process_rig *r,const char *group,uint32_t capacity,uint32_t lanes) {
    memset(r,0,sizeof(*r));
    atomic_store(&rig_live_clock,1);
    rig_config c;memset(&c,0,sizeof(c));
    c.lanes=lanes;c.pool.queue_capacity=4;c.pool.deferrable_capacity=4;
    rig_open(&r->g,&c);
    aios_processes_config p={capacity,group?AIOS_CONTAIN_REQUIRED:AIOS_CONTAIN_NONE,group,0,geteuid()==0?AIOS_PROCESSES_AS_ROOT:0,{0,0}};
    CHECK(aios_processes_create(&p,&r->p)==AIOS_OK);
    aios_workload_adapter a;CHECK(aios_processes_adapter_sized(r->p,&a,sizeof(a))==AIOS_OK);
    aios_workloads_config t;aios_workloads_defaults(&t);
    t.capacity=capacity;t.output_bytes=16384;t.measure_ns=20000000;
    CHECK(aios_workloads_create(&r->g.platform,&t,&a,r->g.authority,&r->t)==AIOS_OK);
    rig_sample(&r->g,lanes,2048*MIB,AIOS_PRESSURE_NORMAL);
}
void rig_processes_shut(process_rig *r) {
    aios_processes_stats s;
    CHECK(aios_workloads_destroy(r->t)==AIOS_OK && aios_processes_get_stats(r->p,&s)==AIOS_OK);
    CHECK(!s.held && !s.children && !s.groups && s.descriptors<=3 && s.started==s.collected);
    CHECK(aios_processes_destroy(r->p)==AIOS_OK);
    rig_finish(&r->g);rig_shut(&r->g);
}
aios_workload_spec guest_spec(void) {
    aios_workload_spec s;memset(&s,0,sizeof(s));
    s.name="guest";s.reserve_bytes=64*MIB;s.links=1;s.link[0]=s.link[1]=(aios_link_config){1,4092,0};
    s.ready=AIOS_READY_LINE;s.ready_line="READY";s.ready_ns=UINT64_C(10000000000);s.stop=AIOS_STOP_BY_INPUT;
    return s;
}
const aios_launch *guest_launch(const char *what,const char *number,uint32_t links) {
    static const char *arguments[4];static aios_launch l;
    arguments[0]="guest";arguments[1]=what;arguments[2]=number;arguments[3]=NULL;
    memset(&l,0,sizeof(l));
    l.program=guest();l.arguments=arguments;l.links=links;
    for(int i=0;i<2;i++){l.link[i].input=3+2*i;l.link[i].output=4+2*i;}
    return &l;
}
int guest_start(process_rig *r,const aios_workload_spec *s,const aios_launch *l,aios_workload *h) {
    MUST(aios_workload_register(r->t,s,h)==AIOS_OK && aios_workload_admit(r->t,*h)==AIOS_OK);
    return aios_workload_start(r->t,*h,l);
}
aios_workload_snapshot guest_look(process_rig *r,aios_workload h) {
    aios_workload_snapshot s;MUST(aios_workload_get_snapshot(r->t,h,&s)==AIOS_OK);return s;
}
void guest_step(process_rig *r,aios_workload h) {
    uint64_t next;
    MUST(aios_workload_step(r->t,h,&next)==AIOS_OK);
    if(next!=UINT64_MAX)(void)aios_processes_wait(r->p,next<UINT64_C(20000000)?next:UINT64_C(20000000));
}
static int is_final(uint32_t state){return state==AIOS_WORKLOAD_ENDED || state==AIOS_WORKLOAD_FAILED;}
aios_workload_snapshot guest_until(process_rig *r,aios_workload h,uint32_t state) {
    uint64_t limit=rig_real_ns()+UINT64_C(12000000000);
    for(;;) {
        guest_step(r,h);
        aios_workload_snapshot s=guest_look(r,h);
        if(s.state==state)return s;
        if(is_final(s.state) || rig_real_ns()>limit) {
            fprintf(stderr,"in state %u, not %u; cause %u end %u code %d; it said [%s] [%s]\n",s.state,state,s.cause,s.end,s.code,
                guest_said(r,h,0),guest_said(r,h,1));
            MUST(0);
        }
    }
}
aios_workload guest_running(process_rig *r,const aios_workload_spec *s,const char *what,const char *number) {
    aios_workload_spec usual=guest_spec();aios_workload h;
    if(!s)s=&usual;
    int rc=guest_start(r,s,guest_launch(what,number,s->links),&h);
    if(rc!=AIOS_OK) {
        aios_processes_stats x;(void)aios_processes_get_stats(r->p,&x);
        fprintf(stderr,"start: %d, step %u, error %d (%s)\n",rc,x.failed_step,x.failed_error,strerror(x.failed_error));
        MUST(0);
    }
    (void)guest_until(r,h,AIOS_WORKLOAD_RUNNING);
    return h;
}
aios_workload_snapshot guest_over(process_rig *r,aios_workload h) {
    uint64_t limit=rig_real_ns()+UINT64_C(12000000000);
    for(;;) {
        aios_workload_snapshot s=guest_look(r,h);
        if(is_final(s.state)) {
            MUST(!s.reserved_bytes && !s.drawn_bytes && s.charge==AIOS_CHARGE_RETURNED && !s.outstanding);
            MUST(aios_workload_retire(r->t,h)==AIOS_OK);
            return s;
        }
        MUST(rig_real_ns()<limit);
        guest_step(r,h);
    }
}
const char *guest_said(process_rig *r,aios_workload h,uint32_t stream) {
    static char text[2][16385];uint32_t n;
    MUST(aios_workload_output(r->t,h,stream,text[stream],16384,&n)==AIOS_OK);
    text[stream][n]=0;
    return text[stream];
}
static uint32_t entries(const char *path) {
    DIR *d=opendir(path);uint32_t n=0;
    MUST(d);
    for(struct dirent *e;(e=readdir(d))!=NULL;)n+=e->d_name[0]!='.';
    closedir(d);
    return n;
}
uint32_t open_descriptors(void){return entries("/proc/self/fd")-1;}
/* Of the whole program, collected or not. */
uint32_t children(void) {
    uint32_t n=0;char path[320],text[4096];
    DIR *d=opendir("/proc/self/task");MUST(d);
    for(struct dirent *e;(e=readdir(d))!=NULL;) {
        if(e->d_name[0]=='.')continue;
        snprintf(path,sizeof(path),"/proc/self/task/%s/children",e->d_name);
        FILE *f=fopen(path,"r");
        if(!f)continue;
        size_t k=fread(text,1,sizeof(text)-1,f);fclose(f);
        for(size_t i=0;i<k;i++)n+=text[i]==' ';
    }
    closedir(d);
    return n;
}
