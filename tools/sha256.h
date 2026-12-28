/* SHA-256 (FIPS 180-4), for files that name each other. Internal to the tools. */
#ifndef AIOS_TOOLS_SHA256_H
#define AIOS_TOOLS_SHA256_H
#include <stddef.h>
void aios_sha256_hex(const void *data,size_t length,char hex[65]);
#endif
