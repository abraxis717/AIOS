/* A runtime with two devices that are not there, for looking at them from other programs.
 *
 *   devices_served    serves diagnostics as "simulated"; reads from standard input:
 *                     freeze (measures nothing new), lose (the first device is gone), quit
 *
 * The first one has memory of its own and says everything about itself; the second one
 * shares that of the computer and says as little as possible. */
#include <aios/instance.h>
#include <aios/simulated.h>
#include <stdio.h>
#include <string.h>
#define MIB (UINT64_C(1)<<20)
#define MUST(call) do {int rc_=(call);if(rc_!=AIOS_OK){fprintf(stderr,#call ": status %d\n",rc_);return 1;}} while(0)
int main(void) {
    aios_profile p;aios_profile_defaults(&p);
    (void)snprintf(p.name,sizeof(p.name),"simulated");
    p.lanes=2;p.contexts=4;p.host_reserve_bytes=0;p.diagnostics=1;
    aios_instance *i;aios_instance_parts part;aios_devices *d;
    MUST(aios_instance_open(&p,&i));MUST(aios_instance_get(i,&part));MUST(aios_instance_devices(i,NULL,&d));
    aios_simulated_device is[2];memset(is,0,sizeof(is));
    (void)snprintf(is[0].info.name,sizeof(is[0].info.name),"Simulated accelerator");
    is[0].info.device_class=AIOS_DEVICE_SIMULATED;is[0].info.unified=AIOS_SUPPORT_NO;is[0].info.domains=is[0].info.engines=1;
    is[0].info.domain[0]=(aios_domain_info){.kind=AIOS_DOMAIN_DEVICE,.known=AIOS_KNOWN_TOTAL|AIOS_KNOWN_ALIGNMENT,.total_bytes=1024*MIB,.alignment=4096};
    is[0].info.engine[0].kinds=AIOS_OPERATION_COMPUTE;
    is[1]=is[0];(void)snprintf(is[1].info.name,sizeof(is[1].info.name),"Simulated, shared memory");
    is[1].info.unified=AIOS_SUPPORT_YES;is[1].info.domain[0]=(aios_domain_info){.kind=AIOS_DOMAIN_UNIFIED,.known=AIOS_KNOWN_ALIGNMENT,.alignment=4096};
    aios_simulation *s;aios_backend b;aios_device_limits l;uint32_t found;aios_device id[3];
    const aios_simulation_config c={.name="simulated",.device=is,.devices=2,.allocations=8,.queues=4,.operations=8,.threads=part.threads};
    MUST(aios_simulation_create(part.platform,&c,&s));MUST(aios_simulation_backend(s,&b));
    aios_device_limits_defaults(&l);l.memory_bytes=512*MIB;l.operations=16;
    aios_simulated_condition now;
    MUST(aios_simulation_get_condition(s,1,&now));now.unmeasured=1;MUST(aios_simulation_set_condition(s,1,&now));
    MUST(aios_simulation_get_condition(s,0,&now));now.held=1;now.others_bytes[0]=256*MIB;MUST(aios_simulation_set_condition(s,0,&now));
    MUST(aios_devices_attach(d,&b,&l,&found));MUST(aios_devices_list(d,id,3,&found));
    aios_device_status t;
    do {MUST(aios_device_get_status(d,id[1],&t));} while(!t.live);
    /* Something to see: 64 MiB allocated here, 16 MiB from outside, and work that does not end. */
    aios_domain m;aios_allocation a[2];aios_queue q;aios_queue_info qi;aios_operation o;aios_native fence;
    MUST(aios_device_domain(d,id[1],0,&m));
    const aios_allocation_spec as={.domain=m,.bytes=64*MIB,.purpose=AIOS_ALLOCATION_SHARED},from={.domain=m,.bytes=16*MIB,.purpose=AIOS_ALLOCATION_SHARED};
    MUST(aios_allocation_create(d,&as,&a[0]));
    const aios_foreign_memory outside={.memory={{99}}};
    MUST(aios_allocation_adopt(d,&from,&outside,&a[1]));
    const aios_queue_spec qs={.device=id[1],.capacity=4};
    MUST(aios_queue_create(d,&qs,&q));MUST(aios_queue_describe(d,q,&qi));
    const aios_allocation_use use={.allocation=a[0],.access=AIOS_ACCESS_WRITE};
    const aios_operation_spec os={.queue=q,.kind=AIOS_OPERATION_COMPUTE,.uses=&use,.use_count=1};
    const aios_simulated_work w={.duration_ns=1000};
    MUST(aios_operation_begin(d,&os,&o));MUST(aios_simulation_submit(s,qi.native,&w,&fence));MUST(aios_operation_submitted(d,o,&fence,1));
    (void)printf("ready\n");(void)fflush(stdout);
    char line[32];
    while(fgets(line,sizeof(line),stdin) && strcmp(line,"quit\n")) {
        MUST(aios_simulation_get_condition(s,0,&now));
        now.frozen=!strcmp(line,"freeze\n");if(!strcmp(line,"lose\n"))now.state=AIOS_DEVICE_GONE;
        MUST(aios_simulation_set_condition(s,0,&now));
        (void)printf("done\n");(void)fflush(stdout);
    }
    MUST(aios_simulation_get_condition(s,0,&now));now.held=0;MUST(aios_simulation_set_condition(s,0,&now));MUST(aios_simulation_ring(s));
    int rc;
    while((rc=aios_queue_destroy(d,q))==AIOS_BUSY){}
    MUST(rc);
    MUST(aios_allocation_release(d,NULL,a[0]));MUST(aios_allocation_release(d,NULL,a[1]));
    MUST(aios_instance_close(i,0));MUST(aios_simulation_destroy(s));
    return 0;
}
