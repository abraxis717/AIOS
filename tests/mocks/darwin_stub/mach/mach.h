/* The few declarations that tools/topology_observe.c uses, after Apple's documentation. */
#ifndef STUB_MACH_H
#define STUB_MACH_H
#include <stdint.h>
typedef unsigned int mach_port_t,mach_msg_type_number_t;
typedef int kern_return_t,integer_t;
typedef integer_t *host_info_t;
typedef struct {integer_t max_cpus,avail_cpus;uint32_t memory_size;integer_t cpu_type,cpu_subtype,cpu_threadtype,physical_cpu,physical_cpu_max,logical_cpu,logical_cpu_max;uint64_t max_mem;} host_basic_info_data_t;
#define HOST_BASIC_INFO 1
#define HOST_BASIC_INFO_COUNT ((mach_msg_type_number_t)(sizeof(host_basic_info_data_t)/sizeof(integer_t)))
#define KERN_SUCCESS 0
mach_port_t mach_host_self(void);
mach_port_t mach_task_self(void);
kern_return_t mach_port_deallocate(mach_port_t,mach_port_t);
kern_return_t host_info(mach_port_t,int,host_info_t,mach_msg_type_number_t *);
#endif
