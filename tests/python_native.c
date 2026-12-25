/* For test_python.py: the layouts that aios.py repeats, and a native callback. */
#include "aios/instance.h"
#include "aios/service.h"
#include <stddef.h>
#include <stdint.h>

#define S(t) #t,sizeof(t)
#define F(t,m) #t "." #m,offsetof(t,m)
typedef struct {const char *name;size_t value;} entry;
static const entry layout[]={
    {S(aios_device)},{S(aios_domain)},{S(aios_domain_info)},{S(aios_engine_info)},
    {S(aios_device_info)},{F(aios_device_info,identity)},{F(aios_device_info,unified)},{F(aios_device_info,domain)},
    {S(aios_device_limits)},{F(aios_device_limits,interval_ns)},{F(aios_device_limits,unmeasured)},
    {S(aios_device_entitlement)},{F(aios_device_entitlement,operations)},{S(aios_device_sample)},{F(aios_device_sample,load_permille)},
    {S(aios_device_status)},{F(aios_device_status,sample)},{F(aios_device_status,live)},{F(aios_device_status,begun)},
    {F(aios_device_status,shortfall_bytes)},{S(aios_domain_status)},{F(aios_domain_status,known)},{F(aios_domain_status,peak_bytes)},
    {S(aios_drone)},{F(aios_drone,generation)},{F(aios_drone,registry_id)},
    {S(aios_request)},{F(aios_request,serial)},{F(aios_request,slot)},
    {S(aios_lane_view)},{F(aios_lane_view,lane)},{F(aios_lane_view,width)},{F(aios_lane_view,attempt)},
    {F(aios_lane_view,operations)},{F(aios_lane_view,scratch)},{F(aios_lane_view,scratch_bytes)},
    {S(aios_request_spec)},{F(aios_request_spec,run)},{F(aios_request_spec,user)},{F(aios_request_spec,width)},
    {F(aios_request_spec,flags)},{F(aios_request_spec,max_attempts)},{F(aios_request_spec,after_count)},
    {F(aios_request_spec,after)},
    {S(aios_completion)},{F(aios_completion,context)},{F(aios_completion,user)},{F(aios_completion,outcome)},
    {F(aios_completion,code)},
    {S(aios_instance_parts)},{F(aios_instance_parts,authority)},{F(aios_instance_parts,resources)},
    {F(aios_instance_parts,pool)},{F(aios_instance_parts,async)},{F(aios_instance_parts,diagnostics)},
    {S(aios_async_stats)},{F(aios_async_stats,duplicates)},{F(aios_async_stats,pending)},
    {F(aios_async_stats,peak_ready)},
    {S(aios_context_config)},
    {S(aios_resource)},{F(aios_resource,slot)},{F(aios_resource,generation)},
    {S(aios_reference)},{F(aios_reference,serial)},{F(aios_reference,slot)},{F(aios_reference,rights)},
    {S(aios_resource_spec)},{F(aios_resource_spec,bytes)},{F(aios_resource_spec,alignment)},
    {F(aios_resource_spec,owner)},{F(aios_resource_spec,flags)},{F(aios_resource_spec,public_rights)},
    {S(aios_external)},{F(aios_external,release)},{F(aios_external,user)},
    {S(aios_entitlement)},{F(aios_entitlement,lane_ceiling)},{F(aios_entitlement,drain)},
    {S(aios_reclaim_request)},{F(aios_reclaim_request,lanes)},
    {S(aios_control_listener_config)},{F(aios_control_listener_config,changed)},
    {S(aios_async_config)},{F(aios_async_config,notify)},{F(aios_async_config,user)},
    {S(aios_service_state)},{F(aios_service_state,connection_limit)},{F(aios_service_state,calls)},
    {S(aios_service_info)},{F(aios_service_info,title)},{F(aios_service_info,software)},{F(aios_service_info,protocol)},
    {F(aios_service_info,capabilities)},{F(aios_service_info,state)},
    {S(aios_client_config)},{F(aios_client_config,timeout_ns)},{F(aios_client_config,piece_bytes)},
    {S(aios_client_event)},{F(aios_client_event,outcome)},{F(aios_client_event,data)},{F(aios_client_event,bytes)},
    {S(aios_peer)},{F(aios_peer,pid)},{F(aios_peer,connection)},
    {S(aios_call_info)},{F(aios_call_info,data)},{F(aios_call_info,peer)},{F(aios_call_info,context)},
    {F(aios_call_info,request)},{F(aios_call_info,state)},
    {S(aios_service_config)},{F(aios_service_config,capabilities)},{F(aios_service_config,private_bytes)},
    {F(aios_service_config,call_ns)},{F(aios_service_config,flags)},{F(aios_service_config,serve)},
    {F(aios_service_config,connected)},{F(aios_service_config,ended)},{F(aios_service_config,disconnected)},
    {F(aios_service_config,user)},
    {S(aios_service_stats)},{F(aios_service_stats,calls)},{F(aios_service_stats,pieces)},{F(aios_service_stats,violations)},
    {S(aios_setup)},{F(aios_setup,shared)},{NULL,0}
};
const entry *native_layout(void);
int native_sum(void *,aios_lane_view *);
int native_fail(void *,aios_lane_view *);
int native_serve(void *,aios_call *,aios_lane_view *);

const entry *native_layout(void){return layout;}
/* user: a count followed by that many numbers; the first becomes their sum. */
int native_sum(void *user,aios_lane_view *lane) {
    int64_t *v=user,sum=0;
    for(int64_t i=1;i<=v[0];i++)sum+=v[i];
    v[0]=sum;lane->operations=1;
    return AIOS_TASK_DONE;
}
int native_fail(void *user,aios_lane_view *lane){(void)user;lane->operations=1;return -77;}
/* An echo that counts what it has served in *user. The library is that of the process. */
typedef struct {int (*describe)(aios_call *,aios_call_info *);int (*answer)(aios_call *,uint32_t,const void *,size_t);uint64_t calls;} served;
int native_serve(void *user,aios_call *call,aios_lane_view *lane) {
    served *s=user;aios_call_info c;(void)lane;
    if(s->describe(call,&c)!=AIOS_OK)return -1;
    int rc=s->answer(call,c.operation,c.data,c.bytes);
    if(rc==AIOS_OK)s->calls++;
    return rc==AIOS_BUSY?AIOS_TASK_DEFER:rc;
}
