/* Which library an application is running with. Optional; part of libaios. */
#ifndef AIOS_VERSION_H
#define AIOS_VERSION_H
#include "aios/api.h"
#ifdef __cplusplus
extern "C" {
#endif
#define AIOS_VERSION_STRING "0.10.0"
const char *aios_version(void);        /* of the loaded library */
uint32_t aios_abi_version(void);       /* compare with AIOS_ABI_VERSION */
#ifdef __cplusplus
}
#endif
#endif
