/* For test_python.py: the layouts that aios.py repeats, and a native callback. */
#include "aios/instance.h"
#include <stddef.h>
#include <stdint.h>

#define S(t) #t,sizeof(t)
#define F(t,m) #t "." #m,offsetof(t,m)
typedef struct {const char *name;size_t value;} entry;
static const entry layout[]={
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
    {S(aios_profile)},{S(aios_tuning)},{NULL,0}
};
const entry *native_layout(void);
int native_sum(void *,aios_lane_view *);
int native_fail(void *,aios_lane_view *);

const entry *native_layout(void){return layout;}
/* user: a count followed by that many numbers; the first becomes their sum. */
int native_sum(void *user,aios_lane_view *lane) {
    int64_t *v=user,sum=0;
    for(int64_t i=1;i<=v[0];i++)sum+=v[i];
    v[0]=sum;lane->operations=1;
    return AIOS_TASK_DONE;
}
int native_fail(void *user,aios_lane_view *lane){(void)user;lane->operations=1;return -77;}
