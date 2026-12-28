#ifndef STUB_SYSCTL_H
#define STUB_SYSCTL_H
#include <stddef.h>
int sysctlbyname(const char *,void *,size_t *,void *,size_t);
size_t strlcpy(char *,const char *,size_t);
#endif
