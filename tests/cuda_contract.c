/* Compiled against NVIDIA's own cuda.h and nvml.h, this fails to build if anything in
 * src/backends/cuda/cuda_api.h is not as they have it. Run by qualification/cuda_contract.sh;
 * not part of the build, because those headers are not. */
#define AIOS_CUDA_OFFICIAL
#include "cuda_api.h"
#include <stdint.h>
#if CUDA_VERSION>=13000
CUresult cuDeviceGetUuid(CUuuid *,CUdevice);     /* no longer in the header, still in the library */
#endif
/* Every function: its symbol, its arguments, its answer. */
#define SAME(field,symbol,arguments) \
    _Static_assert(__builtin_types_compatible_p(__typeof__(&symbol),CUresult (*) arguments),#symbol);
AIOS_CUDA_DRIVER(SAME,SAME)
#undef SAME
#define SAME(field,symbol,arguments) \
    _Static_assert(__builtin_types_compatible_p(__typeof__(&symbol),nvmlReturn_t (*) arguments),#symbol);
AIOS_CUDA_MANAGEMENT(SAME)
#undef SAME
#define EQUAL(name,value) _Static_assert(name==value,#name);
AIOS_CUDA_VALUES(EQUAL)
/* Every type that is passed, as it is declared without them. */
_Static_assert(sizeof(CUresult)==sizeof(unsigned) && (CUresult)-1>0,"CUresult");
_Static_assert(sizeof(nvmlReturn_t)==sizeof(unsigned) && (nvmlReturn_t)-1>0,"nvmlReturn_t");
_Static_assert(sizeof(CUdevice_attribute)==sizeof(unsigned),"CUdevice_attribute");
_Static_assert(__builtin_types_compatible_p(CUdevice,int),"CUdevice");
_Static_assert(__builtin_types_compatible_p(CUdeviceptr,unsigned long long),"CUdeviceptr");
_Static_assert(__builtin_types_compatible_p(CUcontext,struct CUctx_st *),"CUcontext");
_Static_assert(__builtin_types_compatible_p(CUstream,struct CUstream_st *),"CUstream");
_Static_assert(__builtin_types_compatible_p(CUevent,struct CUevent_st *),"CUevent");
_Static_assert(__builtin_types_compatible_p(nvmlDevice_t,struct nvmlDevice_st *),"nvmlDevice_t");
_Static_assert(sizeof(CUuuid)==16,"CUuuid");
_Static_assert(sizeof(nvmlMemory_t)==24 && offsetof(nvmlMemory_t,free)==8 && offsetof(nvmlMemory_t,used)==16,"nvmlMemory_t");
_Static_assert(sizeof(nvmlUtilization_t)==8 && offsetof(nvmlUtilization_t,memory)==4,"nvmlUtilization_t");
_Static_assert(sizeof(nvmlPciInfo_t)==68 && offsetof(nvmlPciInfo_t,domain)==16 && offsetof(nvmlPciInfo_t,pciDeviceId)==28 &&
               offsetof(nvmlPciInfo_t,busId)==36,"nvmlPciInfo_t");
int main(void){return 0;}
