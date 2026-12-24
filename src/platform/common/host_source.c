#include "aios/host.h"
int aios_host_source(void *source,aios_resource_sample *out) {
    return aios_host_sampler_sample(source,out,NULL);
}
