/* The part of two documented interfaces that the adapter uses: the CUDA driver API
 * (cuda.h) and the NVIDIA management library (nvml.h). Written down here so that
 * nothing of NVIDIA's is needed to build. qualification/cuda_contract.sh compares it with
 * their headers and libraries, type by type; with AIOS_CUDA_OFFICIAL the adapter itself is
 * compiled against them. */
#ifndef AIOS_CUDA_API_H
#define AIOS_CUDA_API_H
#include <stddef.h>
#ifdef AIOS_CUDA_OFFICIAL
#include <cuda.h>
#include <nvml.h>
/* The names below are those of the symbols, which the header maps its own to. */
#undef cuDeviceTotalMem
#undef cuMemGetInfo
#undef cuMemAlloc
#undef cuMemFree
#undef cuMemAllocHost
#undef cuMemcpyHtoDAsync
#undef cuMemcpyDtoHAsync
#undef cuMemcpyDtoDAsync
#undef cuCtxPopCurrent
#undef cuCtxPushCurrent
#undef cuStreamDestroy
#undef cuEventDestroy
#undef cuDevicePrimaryCtxRelease
#undef cuDeviceGetUuid
#undef cuStreamGetCtx
#undef nvmlInit
#undef nvmlDeviceGetPciInfo
#define V(name,value)
#else
typedef unsigned CUresult;                 /* an enumeration there */
typedef int CUdevice;
typedef unsigned long long CUdeviceptr;
typedef struct CUctx_st *CUcontext;
typedef struct CUstream_st *CUstream;
typedef struct CUevent_st *CUevent;
typedef struct {char bytes[16];} CUuuid;
typedef unsigned CUdevice_attribute;       /* an enumeration there */
typedef unsigned nvmlReturn_t;             /* an enumeration there */
typedef struct nvmlDevice_st *nvmlDevice_t;
typedef struct {unsigned long long total,free,used;} nvmlMemory_t;
typedef struct {unsigned gpu,memory;} nvmlUtilization_t;
typedef struct {
    char busIdLegacy[16];
    unsigned domain,bus,device,pciDeviceId,pciSubSystemId;
    char busId[32];
} nvmlPciInfo_t;
#define V(name,value) name=value,
#endif
#define AIOS_CUDA_VALUES(V) \
    V(CUDA_SUCCESS,0) V(CUDA_ERROR_OUT_OF_MEMORY,2) V(CUDA_ERROR_DEINITIALIZED,4) V(CUDA_ERROR_NO_DEVICE,100) \
    V(CUDA_ERROR_INVALID_CONTEXT,201) V(CUDA_ERROR_ECC_UNCORRECTABLE,214) V(CUDA_ERROR_PEER_ACCESS_UNSUPPORTED,217) V(CUDA_ERROR_NVLINK_UNCORRECTABLE,220) \
    V(CUDA_ERROR_NOT_READY,600) V(CUDA_ERROR_ILLEGAL_ADDRESS,700) V(CUDA_ERROR_LAUNCH_TIMEOUT,702) \
    V(CUDA_ERROR_CONTEXT_IS_DESTROYED,709) V(CUDA_ERROR_ASSERT,710) V(CUDA_ERROR_HARDWARE_STACK_ERROR,714) \
    V(CUDA_ERROR_LAUNCH_FAILED,719) V(CUDA_ERROR_NOT_SUPPORTED,801) \
    V(CU_DEVICE_ATTRIBUTE_INTEGRATED,18) V(CU_DEVICE_ATTRIBUTE_UNIFIED_ADDRESSING,41) \
    V(CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR,75) V(CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR,76) \
    V(CU_EVENT_DISABLE_TIMING,2) V(CU_STREAM_NON_BLOCKING,1) \
    V(NVML_SUCCESS,0) V(NVML_ERROR_GPU_IS_LOST,15) V(NVML_ERROR_RESET_REQUIRED,16)
#ifndef AIOS_CUDA_OFFICIAL
enum {AIOS_CUDA_VALUES(V)};
#endif
#undef V
/* In cuda.h only since 12.4 and 13: named by number, so that older ones do as well. */
enum {AIOS_CUDA_CONTAINED=226,AIOS_CUDA_TENSOR_MEMORY_LEAK=721};

/* F(name in the table, symbol, arguments); all answer CUresult. O: may be missing. */
#define AIOS_CUDA_DRIVER(F,O) \
    F(init,cuInit,(unsigned)) \
    F(version,cuDriverGetVersion,(int *)) \
    F(count,cuDeviceGetCount,(int *)) \
    F(get,cuDeviceGet,(CUdevice *,int)) \
    F(name,cuDeviceGetName,(char *,int,CUdevice)) \
    O(uuid,cuDeviceGetUuid,(CUuuid *,CUdevice)) \
    O(uuid2,cuDeviceGetUuid_v2,(CUuuid *,CUdevice)) \
    F(total,cuDeviceTotalMem_v2,(size_t *,CUdevice)) \
    F(attribute,cuDeviceGetAttribute,(int *,CUdevice_attribute,CUdevice)) \
    F(peer,cuDeviceCanAccessPeer,(int *,CUdevice,CUdevice)) \
    F(retain,cuDevicePrimaryCtxRetain,(CUcontext *,CUdevice)) \
    F(release,cuDevicePrimaryCtxRelease_v2,(CUdevice)) \
    F(push,cuCtxPushCurrent_v2,(CUcontext)) \
    F(pop,cuCtxPopCurrent_v2,(CUcontext *)) \
    F(device,cuCtxGetDevice,(CUdevice *)) \
    F(info,cuMemGetInfo_v2,(size_t *,size_t *)) \
    F(alloc,cuMemAlloc_v2,(CUdeviceptr *,size_t)) \
    F(free,cuMemFree_v2,(CUdeviceptr)) \
    F(alloc_host,cuMemAllocHost_v2,(void **,size_t)) \
    F(free_host,cuMemFreeHost,(void *)) \
    F(to_device,cuMemcpyHtoDAsync_v2,(CUdeviceptr,const void *,size_t,CUstream)) \
    F(to_host,cuMemcpyDtoHAsync_v2,(void *,CUdeviceptr,size_t,CUstream)) \
    F(within,cuMemcpyDtoDAsync_v2,(CUdeviceptr,CUdeviceptr,size_t,CUstream)) \
    F(between,cuMemcpyPeerAsync,(CUdeviceptr,CUcontext,CUdeviceptr,CUcontext,size_t,CUstream)) \
    F(stream_create,cuStreamCreate,(CUstream *,unsigned)) \
    F(stream_destroy,cuStreamDestroy_v2,(CUstream)) \
    F(stream_query,cuStreamQuery,(CUstream)) \
    F(stream_context,cuStreamGetCtx,(CUstream,CUcontext *)) \
    F(event_create,cuEventCreate,(CUevent *,unsigned)) \
    F(event_record,cuEventRecord,(CUevent,CUstream)) \
    F(event_query,cuEventQuery,(CUevent)) \
    F(event_destroy,cuEventDestroy_v2,(CUevent)) \
    O(error_name,cuGetErrorName,(CUresult,const char **))
/* The same, answering nvmlReturn_t. */
#define AIOS_CUDA_MANAGEMENT(F) \
    F(init,nvmlInit_v2,(void)) \
    F(shutdown,nvmlShutdown,(void)) \
    F(by_uuid,nvmlDeviceGetHandleByUUID,(const char *,nvmlDevice_t *)) \
    F(memory,nvmlDeviceGetMemoryInfo,(nvmlDevice_t,nvmlMemory_t *)) \
    F(utilization,nvmlDeviceGetUtilizationRates,(nvmlDevice_t,nvmlUtilization_t *)) \
    F(pci,nvmlDeviceGetPciInfo_v3,(nvmlDevice_t,nvmlPciInfo_t *))
#endif
