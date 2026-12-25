/* Layout of the public structs on 64-bit LP64 targets (Linux and macOS x86_64
 * share it). Changing any of these is an ABI break and needs a new
 * AIOS_ABI_VERSION. The source-compatibility witness is test_substrate.c,
 * written against the first version of the API and not modified since. */
#include "aios/api.h"
#include "aios/async.h"
#include "aios/context.h"
#include "aios/control.h"
#include "aios/exchange.h"
#include "aios/fms.h"
#include "aios/host.h"
#include "aios/ledger.h"
#include "aios/memory.h"
#include "aios/pool.h"
#include "aios/resource.h"
#include "aios/service.h"
#include "support/aios_test.h"
#include <stddef.h>

#define SIZE(t,n) _Static_assert(sizeof(t)==(n),"size of " #t)
#define AT(t,m,n) _Static_assert(offsetof(t,m)==(n),"offset of " #t "." #m)
#if UINTPTR_MAX==UINT64_MAX
SIZE(aios_platform,48);SIZE(aios_resource_sample,48);SIZE(aios_governor_config,72);
SIZE(aios_resource_usage,24);SIZE(aios_entitlement,56);SIZE(aios_governor,152);
SIZE(aios_ticket,32);SIZE(aios_counters,56);SIZE(aios_drone,16);
SIZE(aios_admission_counters,24);
AT(aios_platform,monotonic_ns,40);AT(aios_resource_sample,capacity_cores,24);
AT(aios_resource_sample,pressure,40);AT(aios_resource_sample,quality,44);
AT(aios_governor_config,reserved_cores,48);AT(aios_governor_config,max_batch,64);
AT(aios_entitlement,resident_ceiling,32);AT(aios_entitlement,drain,48);
AT(aios_governor,previous,72);AT(aios_governor,recovery_count,144);
AT(aios_ticket,reserved,28);
/* Added in S2. */
SIZE(aios_lane,16);SIZE(aios_lane_status,16);SIZE(aios_fms_graduated,16);SIZE(aios_fms_demand,32);
SIZE(aios_reservation,32);SIZE(aios_ledger_usage,144);SIZE(aios_thread_ops,72);
SIZE(aios_task_id,24);SIZE(aios_lane_view,96);SIZE(aios_task,48);SIZE(aios_pool_config,24);
SIZE(aios_pool_stats,184);
AT(aios_lane_view,operations,68);AT(aios_lane_view,scratch,72);AT(aios_task,run,16);
AT(aios_task,flags,44);AT(aios_ledger_usage,reservations,80);AT(aios_pool_stats,workers,136);
AT(aios_ticket,width,24);AT(aios_drone,registry_id,8);
/* Added in S3. */
SIZE(aios_ledger_class,32);SIZE(aios_memory_ops,48);SIZE(aios_memory_config,16);SIZE(aios_block,24);
SIZE(aios_block_info,48);SIZE(aios_memory_account,24);SIZE(aios_memory_stats,144);
SIZE(aios_resource,16);SIZE(aios_reference,24);SIZE(aios_directory_config,8);SIZE(aios_resource_spec,48);
SIZE(aios_resource_info,48);SIZE(aios_directory_stats,72);SIZE(aios_context_config,8);
SIZE(aios_context_status,24);
AT(aios_memory_ops,discard,32);AT(aios_resource_spec,owner,24);AT(aios_resource_spec,flags,40);
AT(aios_memory_stats,blocks,120);AT(aios_directory_stats,resources,48);
/* Added in S4. */
SIZE(aios_reclaim_request,24);SIZE(aios_control_config,40);SIZE(aios_control_latency,24);
SIZE(aios_control_stats,264);
SIZE(aios_external,24);SIZE(aios_external_stats,48);
SIZE(aios_control_pace,40);SIZE(aios_control_pace_stats,72);AT(aios_control_pace,look,24);
AT(aios_control_stats,sampling,136);AT(aios_control_stats,phase,256);
SIZE(aios_control_listener_config,24);      /* S9 */
/* Added in S5. */
SIZE(aios_request,24);SIZE(aios_async_config,24);SIZE(aios_request_spec,144);
AT(aios_request_spec,after,48);
SIZE(aios_completion,56);AT(aios_completion,outcome,48);
SIZE(aios_async_stats,96);AT(aios_async_stats,pending,72);
SIZE(aios_pool_direct_stats,48);
/* Added in S6. */
SIZE(aios_port,16);SIZE(aios_exchange_config,8);SIZE(aios_channel_config,40);
SIZE(aios_message_spec,48);AT(aios_message_spec,tag,32);
SIZE(aios_message,64);AT(aios_message,reference,40);
SIZE(aios_publication_config,40);
SIZE(aios_port_info,96);AT(aios_port_info,kind,72);
SIZE(aios_exchange_stats,112);AT(aios_exchange_stats,messages_queued,96);
/* Added in S9; aios_control_listener_config is with S4. */
SIZE(aios_service_state,24);SIZE(aios_service_info,176);AT(aios_service_info,protocol,128);
AT(aios_service_info,capabilities,144);SIZE(aios_client_config,32);SIZE(aios_client_event,40);
AT(aios_client_event,data,24);SIZE(aios_peer,24);SIZE(aios_call_info,96);AT(aios_call_info,request,64);
SIZE(aios_service_config,112);AT(aios_service_config,serve,72);SIZE(aios_service_stats,112);
#endif
_Static_assert(AIOS_ABI_VERSION==1u,"ABI version");
_Static_assert(AIOS_OK==0 && AIOS_REFUSED==1 && AIOS_BUSY==2 && AIOS_INVALID==-1 &&
               AIOS_STALE==-2 && AIOS_FOREIGN==-3 && AIOS_OVERFLOW==-4 &&
               AIOS_NOMEM==-5 && AIOS_INTERNAL==-6,"status values");
_Static_assert(AIOS_PRESSURE_UNKNOWN==0 && AIOS_PRESSURE_NORMAL==1 &&
               AIOS_PRESSURE_WARNING==2 && AIOS_PRESSURE_CRITICAL==4,"pressure values");
_Static_assert(AIOS_SAMPLE_INVALID==0 && AIOS_SAMPLE_PENDING==1 &&
               AIOS_SAMPLE_FRESH==2 && AIOS_SAMPLE_STALE==3,"quality values");

_Static_assert(AIOS_MEMORY_SHARED_IMMUTABLE==0 && AIOS_MEMORY_PRIVATE_CONTEXT==1 &&
               AIOS_MEMORY_LANE_SCRATCH==2 && AIOS_MEMORY_RUNTIME_METADATA==3 &&
               AIOS_MEMORY_COMMUNICATION==4 && AIOS_MEMORY_CLASSES==4,"memory classes");
_Static_assert(AIOS_TASK_DONE==0 && AIOS_TASK_DEFER==1 && AIOS_TASK_YIELD==2 &&
               AIOS_TASK_COMPLETED==0 && AIOS_TASK_FAILED==1 && AIOS_TASK_CANCELLED==2,"task values");
_Static_assert(AIOS_SERVICE_PROTOCOL==1u && AIOS_CLIENT_PIECE==1 && AIOS_CLIENT_END==2 && AIOS_CLIENT_STATE==3 &&
               AIOS_CALL_DONE==0 && AIOS_CALL_FAILED==1 && AIOS_CALL_CANCELLED==2 && AIOS_CALL_EXPIRED==3 &&
               AIOS_CALL_REFUSED==4 && AIOS_CALL_LOST==5 && AIOS_SERVICE_READY==1 && AIOS_SERVICE_WAITING==2 &&
               AIOS_SERVICE_CLOSING==3,"service values");

int main(void) {
    /* The optional POSIX adapter fills every operation. */
    aios_platform p;
    CHECK(aios_posix_platform(&p)==AIOS_OK);
    CHECK(p.mutex_create && p.mutex_lock && p.mutex_unlock && p.mutex_destroy && p.monotonic_ns);
    CHECK(aios_posix_platform(NULL)==AIOS_INVALID);
    uint64_t a=0,b=0;
    CHECK(p.monotonic_ns(p.context,&a)==0 && p.monotonic_ns(p.context,&b)==0 && a && b>=a);
    SUITE_END("abi");
    return 0;
}
