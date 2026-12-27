#include "elpis_profile.h"
#include <string.h>

/* A frame goes to a pipe with one write, which takes all of it or nothing. */
_Static_assert(ELPIS_PACKET_MAX==ELPIS_FRAME_MAX+AIOS_LINK_PREFIX && ELPIS_PACKET_MAX<=AIOS_LINK_FRAME_MAX,"one write");

/* --- how to start it ------------------------------------------------------------------ */
int elpis_profile_fill(elpis_profile *p,const char *program,uint64_t ceiling,int abi) {
    if(p)memset(p,0,sizeof(*p));
    if(!p || !program || program[0]!='/' || ceiling<ELPIS_CEILING_MIN || ceiling>ELPIS_CEILING_MAX || abi<ELPIS_LANDLOCK_ABI || abi>9999)
        return AIOS_INVALID;
    aios_workload_spec *s=&p->spec;
    s->name="elpis";s->reserve_bytes=s->ceiling_bytes=ceiling;s->declared_bytes=ELPIS_RESIDENCY_MAX;
    s->tasks=1;s->links=ELPIS_LANES;
    /* Only what the two questions and their answers need: a longer frame ends the link. */
    s->link[ELPIS_MODEL_LANE]=(aios_link_config){ELPIS_INSPECT_ERROR,ELPIS_INSPECT_REPLY,UINT64_C(1000000000)};
    s->link[ELPIS_OPERATOR_LANE]=(aios_link_config){ELPIS_STATUS_REQUEST,ELPIS_STATUS_REPLY,UINT64_C(1000000000)};
    memcpy(p->ready_line,ELPIS_ARMED,sizeof(ELPIS_ARMED)-1);
    char *end=p->ready_line+sizeof(ELPIS_ARMED)-1,digits[5];int n=0;
    do digits[n++]=(char)('0'+abi%10);while((abi/=10)!=0);
    while(n)*end++=digits[--n];
    s->ready=AIOS_READY_LINE;s->ready_line=p->ready_line;s->ready_ns=UINT64_C(10000000000);
    s->stop=AIOS_STOP_BY_INPUT;
    p->arguments[0]="elpis_cognitive_host";
    aios_launch *l=&p->launch;
    l->program=program;l->arguments=p->arguments;l->links=ELPIS_LANES;l->flags=AIOS_LAUNCH_NONBLOCKING;
    for(int i=0;i<ELPIS_LANES;i++){l->link[i].input=3+2*i;l->link[i].output=4+2*i;}
    return AIOS_OK;
}
static int all_met(const elpis_finding *f,uint32_t n) {
    for(uint32_t i=0;i<n;i++)if(f[i].verdict!=ELPIS_MET)return AIOS_REFUSED;
    return AIOS_OK;
}
#define FINDING(ok,text,from) out[n++]=(elpis_finding){text,from,(ok)?ELPIS_MET:ELPIS_NOT_MET}
int elpis_contract_check(const aios_workload_spec *s,const aios_launch *l,uint32_t containment,elpis_finding out[ELPIS_CONTRACT]) {
    if(!s || !l || !out)return AIOS_INVALID;
    uint32_t n=0;
    const uint64_t ceiling=s->ceiling_bytes?s->ceiling_bytes:s->reserve_bytes;
    const size_t armed=sizeof(ELPIS_ARMED)-1;
    FINDING(l->arguments && l->arguments[0] && !l->arguments[1],"no arguments","host_main.rs main");
    FINDING(s->links==2 && l->links==2 && l->link[0].input==3 && l->link[0].output==4 && l->link[1].input==5 && l->link[1].output==6,
        "model lane on 3 and 4, operator lane on 5 and 6","model_ipc.c in_fd, out_fd");
    FINDING(l->flags&AIOS_LAUNCH_NONBLOCKING,"nonblocking ends of the lanes","ipc_guard.c pipe_fd_mode");
    FINDING(s->links==2 && s->link[0].payload_max<=ELPIS_FRAME_MAX && s->link[1].payload_max<=ELPIS_FRAME_MAX &&
        s->link[0].payload_min<=ELPIS_INSPECT_ERROR && s->link[0].payload_max>=ELPIS_INSPECT_REPLY &&
        s->link[1].payload_min<=ELPIS_STATUS_REQUEST && s->link[1].payload_max>=ELPIS_STATUS_REPLY,
        "frames of 1 to 2308 bytes after a 32-bit length","model_ipc.h, model_ipc.c cr6_ipc_receive");
    FINDING(containment==AIOS_CONTAIN_REQUIRED && ceiling>=ELPIS_CEILING_MIN && ceiling<=ELPIS_CEILING_MAX,
        "an enforced limit of 128 MiB to 4 GiB","ipc_guard.c resource_bounds");
    FINDING(containment==AIOS_CONTAIN_REQUIRED,"no swap for its control group","ipc_guard.c resource_bounds");
    FINDING(s->tasks==1,"one task","ipc_guard.c one_task");
    /* Its guard opens files of /proc one after the other, beside the seven it is given. */
    FINDING((!l->descriptors || l->descriptors>8) && (!l->address_bytes || l->address_bytes>=ceiling),
        "no narrower limit in its way","ipc_guard.c resource_bounds, one_task");
    FINDING(s->ready==AIOS_READY_LINE && s->ready_line && !strncmp(s->ready_line,ELPIS_ARMED,armed) && s->ready_line[armed],
        "ready when its guard says so on standard output","ipc_guard.c cr6_ipc_guard");
    FINDING(s->stop==AIOS_STOP_BY_INPUT,"ends when both lanes are closed, not by a signal","host_loop.rs run");
    return all_met(out,n);
}
static elpis_verdict verdict(int known,int ok){return known<0?ELPIS_NOT_KNOWN:ok?ELPIS_MET:ELPIS_NOT_MET;}
int elpis_host_check(const elpis_host_facts *h,elpis_finding out[ELPIS_PREREQUISITES]) {
    if(!h || !out)return AIOS_INVALID;
    const char *guard="ipc_guard.c cr6_ipc_guard",*bounds="ipc_guard.c resource_bounds";
    const elpis_finding all[ELPIS_PREREQUISITES]={
        {"Linux on x86-64",guard,verdict(h->linux_x86_64,h->linux_x86_64)},
        {"not the superuser",guard,verdict(h->ordinary_user,h->ordinary_user)},
        {"no effective or permitted capabilities","ipc_guard.c no_caps",verdict(h->no_capabilities,h->no_capabilities)},
        {"control groups v2 alone","ipc_guard.c cgroup_path",verdict(h->only_cgroup2,h->only_cgroup2)},
        {"a delegated group that can limit memory",bounds,verdict(h->group_memory,h->group_memory)},
        {"a delegated group that can limit swap",bounds,verdict(h->group_swap,h->group_swap)},
        {"no swap on the whole machine",bounds,verdict(h->swaps,h->swaps==0)},
        {"Landlock, version 5 or later",guard,verdict(h->landlock_abi,h->landlock_abi>=ELPIS_LANDLOCK_ABI)},
        {"system call filters",guard,verdict(h->seccomp,h->seccomp)},
        {"closing a range of descriptors",guard,verdict(h->close_range,h->close_range)},
        {"2312 bytes in one write to a pipe","ipc_guard.c pipe_fd_mode",verdict(h->pipe_buf,h->pipe_buf>=ELPIS_PACKET_MAX)},
    };
    memcpy(out,all,sizeof(all));
    return all_met(out,ELPIS_PREREQUISITES);
}

/* --- two questions --------------------------------------------------------------------- */
static void put(uint8_t *p,unsigned n,uint64_t v){for(unsigned i=0;i<n;i++)p[i]=(uint8_t)(v>>(8*i));}
static uint64_t get(const uint8_t *p,unsigned n){uint64_t v=0;for(unsigned i=0;i<n;i++)v|=(uint64_t)p[i]<<(8*i);return v;}
static elpis_coordinate coordinate(const uint8_t *p) {
    elpis_coordinate c;
    memcpy(c.session,p,32);c.instance=get(p+32,8);c.generation=get(p+40,8);
    memcpy(c.state_root,p+48,32);c.store_instance=get(p+80,8);c.revision=get(p+88,8);
    return c;
}
void elpis_inspect_encode(uint64_t number,uint8_t out[ELPIS_INSPECT_REQUEST]) {
    memset(out,0,ELPIS_INSPECT_REQUEST);           /* no payload, status and reserved zero */
    memcpy(out,"ELQ1",4);put(out+4,2,1);put(out+6,2,1);put(out+16,8,number);
}
int elpis_inspect_decode(uint64_t number,const uint8_t *p,uint32_t bytes,elpis_inspection *out) {
    if(!out)return AIOS_INVALID;
    memset(out,0,sizeof(*out));
    if(!p || !number)return AIOS_INVALID;
    if(bytes!=ELPIS_INSPECT_ERROR && bytes!=ELPIS_INSPECT_REPLY)return AIOS_LOST;
    const uint32_t status=(uint32_t)get(p+12,4);
    /* 1 would be a proposal, which nobody has asked for. */
    if(memcmp(p,"ELR1",4) || get(p+4,2)!=1 || get(p+6,2)!=1 || get(p+8,4)!=bytes-ELPIS_INSPECT_ERROR || status>7 || status==1 ||
       (status==0)!=(bytes==ELPIS_INSPECT_REPLY) || get(p+16,8)!=number || get(p+24,8))return AIOS_LOST;
    if(status==0) {
        p+=ELPIS_INSPECT_ERROR;
        if(get(p+120,8))return AIOS_LOST;
        out->at=coordinate(p);
        out->physical=(uint32_t)get(p+96,4);out->adaptive=(uint32_t)get(p+100,4);
        out->records=(uint32_t)get(p+104,4);out->links=(uint32_t)get(p+108,4);out->payload_bytes=get(p+112,8);
    }
    out->status=status;
    return AIOS_OK;
}
void elpis_status_encode(uint64_t number,uint8_t out[ELPIS_STATUS_REQUEST]) {
    memset(out,0,ELPIS_STATUS_REQUEST);            /* no proposal */
    memcpy(out,"ELO1",4);put(out+4,2,1);put(out+6,2,1);put(out+8,8,number);
}
int elpis_status_decode(uint64_t number,const uint8_t *p,uint32_t bytes,elpis_status *out) {
    static const uint8_t none[96];
    if(!out)return AIOS_INVALID;
    memset(out,0,sizeof(*out));
    if(!p || !number)return AIOS_INVALID;
    if(bytes!=ELPIS_STATUS_REPLY)return AIOS_LOST;
    const uint32_t status=(uint32_t)get(p+8,4);
    if(memcmp(p,"EOR1",4) || get(p+4,2)!=1 || get(p+6,2)!=1 || (status!=0 && status!=6) || get(p+16,8)!=number ||
       (status && memcmp(p+32,none,96)))return AIOS_LOST;
    out->status=status;out->detail=(uint32_t)get(p+12,4);out->pending=get(p+24,8);out->at=coordinate(p+32);
    return AIOS_OK;
}
int elpis_ask(aios_workloads *t,aios_workload h,uint32_t which,elpis_lane *l,uint64_t answer_ns) {
    if(!l || which>=ELPIS_LANES || !answer_ns)return AIOS_INVALID;
    if(l->over)return AIOS_LOST;
    if(l->asked!=l->answered)return AIOS_BUSY;
    if(l->asked>=ELPIS_REQUESTS)return AIOS_REFUSED;
    uint8_t frame[ELPIS_INSPECT_REQUEST];
    const uint64_t number=l->asked+1;
    if(which==ELPIS_MODEL_LANE)elpis_inspect_encode(number,frame);else elpis_status_encode(number,frame);
    int rc=aios_workload_send(t,h,which,frame,which==ELPIS_MODEL_LANE?ELPIS_INSPECT_REQUEST:ELPIS_STATUS_REQUEST,answer_ns);
    if(rc==AIOS_OK)l->asked=number;
    else if(rc==AIOS_LOST)l->over=1;
    return rc;
}
static int hear(aios_workloads *t,aios_workload h,uint32_t which,elpis_lane *l,uint8_t *frame,uint32_t size,uint32_t *n) {
    if(l->over)return AIOS_LOST;
    int rc=aios_workload_receive(t,h,which,frame,size,n);
    if(rc==AIOS_OK && l->asked==l->answered)rc=AIOS_LOST;      /* nobody has asked */
    if(rc==AIOS_EXPIRED) {
        /* Never written: the host has not seen the number, and expects it next. */
        aios_workload_snapshot s;
        if(aios_workload_get_snapshot(t,h,&s)==AIOS_OK && s.link[which].condition==AIOS_LINK_OPEN){l->asked=l->answered;return rc;}
        l->over=1;
    } else if(rc!=AIOS_OK && rc!=AIOS_BUSY)l->over=1;
    return rc;
}
int elpis_hear_inspection(aios_workloads *t,aios_workload h,elpis_lane *l,elpis_inspection *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!l || !out)return AIOS_INVALID;
    uint8_t frame[ELPIS_INSPECT_REPLY];uint32_t n;
    int rc=hear(t,h,ELPIS_MODEL_LANE,l,frame,sizeof(frame),&n);
    if(rc!=AIOS_OK)return rc;
    rc=elpis_inspect_decode(l->asked,frame,n,out);
    if(rc==AIOS_OK)l->answered=l->asked;else l->over=1;
    return rc;
}
int elpis_hear_status(aios_workloads *t,aios_workload h,elpis_lane *l,elpis_status *out) {
    if(out)memset(out,0,sizeof(*out));
    if(!l || !out)return AIOS_INVALID;
    uint8_t frame[ELPIS_STATUS_REPLY];uint32_t n;
    int rc=hear(t,h,ELPIS_OPERATOR_LANE,l,frame,sizeof(frame),&n);
    if(rc!=AIOS_OK)return rc;
    rc=elpis_status_decode(l->asked,frame,n,out);
    if(rc==AIOS_OK)l->answered=l->asked;else l->over=1;
    return rc;
}
