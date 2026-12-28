/* The documented read-only queries of the i915 and xe drivers. Built with the kernel's
   headers for programs; without them every question is answered with "not built". */
#define _GNU_SOURCE
#include "linux_inventory.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#if defined(AIOS_NATIVE_DRM) && AIOS_NATIVE_DRM
#include <drm/i915_drm.h>
#include <drm/xe_drm.h>
/* What inventory_gpu.c reads by number is what these headers describe. */
#define AT(type,field,at) _Static_assert(offsetof(struct type,field)==(at),#type "." #field)
#define LONG(type,bytes) _Static_assert(sizeof(struct type)==(bytes),#type)
AT(drm_i915_query_topology_info,max_slices,2);AT(drm_i915_query_topology_info,max_subslices,4);
AT(drm_i915_query_topology_info,max_eus_per_subslice,6);AT(drm_i915_query_topology_info,subslice_offset,8);
AT(drm_i915_query_topology_info,subslice_stride,10);AT(drm_i915_query_topology_info,eu_offset,12);
AT(drm_i915_query_topology_info,eu_stride,14);AT(drm_i915_query_topology_info,data,16);
AT(drm_i915_query_engine_info,engines,16);LONG(drm_i915_engine_info,56);AT(drm_i915_engine_info,flags,8);
AT(drm_i915_engine_info,capabilities,16);AT(drm_i915_engine_info,logical_instance,24);
AT(drm_i915_query_memory_regions,regions,16);LONG(drm_i915_memory_region_info,88);
AT(drm_i915_memory_region_info,probed_size,8);AT(drm_i915_memory_region_info,probed_cpu_visible_size,24);
AT(drm_xe_query_config,info,8);AT(drm_xe_query_mem_regions,mem_regions,8);LONG(drm_xe_mem_region,88);
AT(drm_xe_mem_region,total_size,8);AT(drm_xe_mem_region,cpu_visible_size,24);
AT(drm_xe_query_gt_list,gt_list,8);LONG(drm_xe_gt,96);AT(drm_xe_gt,tile_id,2);AT(drm_xe_gt,gt_id,4);AT(drm_xe_gt,near_mem_regions,16);
AT(drm_xe_query_engines,engines,8);LONG(drm_xe_engine,32);AT(drm_xe_query_topology_mask,mask,8);
_Static_assert(I915_ENGINE_CLASS_RENDER==0 && I915_ENGINE_CLASS_COMPUTE==4 && I915_MEMORY_CLASS_DEVICE==1,"classes of i915");
_Static_assert(DRM_XE_ENGINE_CLASS_RENDER==0 && DRM_XE_ENGINE_CLASS_COMPUTE==4 && DRM_XE_ENGINE_CLASS_VM_BIND==5,"classes of xe");
_Static_assert(DRM_XE_TOPO_DSS_GEOMETRY==1 && DRM_XE_TOPO_DSS_COMPUTE==2 && DRM_XE_TOPO_EU_PER_DSS==4,"masks of xe");

static ask_state because(int error) {
    return error==EACCES || error==EPERM?ASK_DENIED:error==EINVAL || error==ENODEV || error==ENOTTY || error==EOPNOTSUPP?ASK_UNSUPPORTED:ASK_FAILED;
}
static int call(int fd,unsigned long request,void *argument) {
    int rc;
    for(int again=0;(rc=ioctl(fd,request,argument))!=0 && errno==EINTR && again<8;again++) {}
    return rc;
}
/* Two calls: how long, then the answer itself. */
static ask_state i915(int fd,uint64_t id,unsigned char *out,size_t room,size_t *n) {
    struct drm_i915_query_item item={.query_id=id};
    struct drm_i915_query query={.num_items=1,.items_ptr=(uintptr_t)&item};
    if(call(fd,DRM_IOCTL_I915_QUERY,&query)!=0)return because(errno);
    if(item.length<=0)return item.length<0?because(-item.length):ASK_UNSUPPORTED;
    if((size_t)item.length>room)return ASK_TOO_LONG;
    const int32_t length=item.length;
    memset(out,0,(size_t)length);item.data_ptr=(uintptr_t)out;
    if(call(fd,DRM_IOCTL_I915_QUERY,&query)!=0)return because(errno);
    if(item.length!=length)return item.length<0?because(-item.length):ASK_FAILED;
    *n=(size_t)length;return ASKED;
}
static ask_state xe(int fd,uint32_t id,unsigned char *out,size_t room,size_t *n) {
    struct drm_xe_device_query query={.query=id};
    if(call(fd,DRM_IOCTL_XE_DEVICE_QUERY,&query)!=0)return because(errno);
    if(!query.size)return ASK_UNSUPPORTED;
    if(query.size>room)return ASK_TOO_LONG;
    const uint32_t length=query.size;
    memset(out,0,length);query.data=(uintptr_t)out;
    if(call(fd,DRM_IOCTL_XE_DEVICE_QUERY,&query)!=0)return because(errno);
    if(query.size!=length)return ASK_FAILED;
    *n=length;return ASKED;
}
ask_state aios_drm_ask(const char *device,ask_what what,unsigned char *out,size_t room,size_t *n) {
    static const uint64_t id[ASKS]={DRM_I915_QUERY_TOPOLOGY_INFO,DRM_I915_QUERY_ENGINE_INFO,DRM_I915_QUERY_MEMORY_REGIONS,
        DRM_XE_DEVICE_QUERY_CONFIG,DRM_XE_DEVICE_QUERY_MEM_REGIONS,DRM_XE_DEVICE_QUERY_GT_LIST,DRM_XE_DEVICE_QUERY_ENGINES,DRM_XE_DEVICE_QUERY_GT_TOPOLOGY};
    *n=0;
    const int fd=open(device,O_RDONLY|O_CLOEXEC|O_NOCTTY|O_NONBLOCK);
    if(fd<0)return because(errno);
    const ask_state s=what<ASK_XE_CONFIG?i915(fd,id[what],out,room,n):xe(fd,(uint32_t)id[what],out,room,n);
    (void)close(fd);
    return s;
}
#else
ask_state aios_drm_ask(const char *device,ask_what what,unsigned char *out,size_t room,size_t *n) {
    (void)device;(void)what;(void)out;(void)room;*n=0;
    return ASK_NOT_BUILT;
}
#endif
