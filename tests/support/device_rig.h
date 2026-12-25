/* The rig with devices: simulated ones, on the settable clock, stepped by hand unless
   threads are asked for. */
#ifndef AIOS_TEST_DEVICE_RIG_H
#define AIOS_TEST_DEVICE_RIG_H
#include "aios/device.h"
#include "aios/simulated.h"
#include "test_rig.h"

#define RIG_DEVICES 4
/* What device i is, in this order. */
enum {
    RIG_DISCRETE=0,                 /* 64 MiB of its own, pinned memory, compute and transfer engines */
    RIG_SECOND=1,                   /* the same with 32 MiB; reaches the first */
    RIG_UNIFIED=2,                  /* the system's memory */
    RIG_LONER=3                     /* as the second, but reaches nobody, and one thing after the other */
};
typedef struct {
    rig g;
    aios_simulation *sim;aios_backend backend;
    aios_devices *d;
    uint32_t count;
    aios_device device[RIG_DEVICES];
    aios_domain memory[RIG_DEVICES],pinned[RIG_DEVICES];
    aios_queue queue[RIG_DEVICES];
} devices_rig;
typedef struct {
    rig_config base;
    uint32_t devices;
    int threads;                    /* of the simulation and of aios_devices */
    uint32_t offers;                /* AIOS_SIMULATED_ */
    aios_devices_config table;      /* devices 0: the defaults */
    uint32_t queue_capacity;        /* 0: 8 */
    uint64_t age_ns;                /* of samples; 0: as in RIG_LIMITS */
    int no_queues,no_pool,closed;   /* closed: no entitlement yet */
} devices_rig_config;
extern const aios_device_limits RIG_LIMITS;     /* all of the memory, 16 operations, 4 under WARNING */
void rig_describe(uint32_t which,aios_simulated_device *);
void rig_devices_open(devices_rig *,const devices_rig_config *);
/* Time passes, and the devices are measured. */
void rig_devices_observe(devices_rig *);
void rig_pass(uint64_t ns);
void rig_condition(devices_rig *,uint32_t device,uint32_t state,uint32_t pressure);
aios_device_status rig_device(devices_rig *,uint32_t device);
aios_domain_status rig_domain(devices_rig *,aios_domain);
aios_simulation_stats rig_simulation(devices_rig *);
/* Statistics, checked for internal consistency. */
aios_devices_stats rig_devices(devices_rig *);
uint32_t rig_step(devices_rig *);
aios_allocation rig_allocate(devices_rig *,aios_domain,uint64_t bytes,uint32_t purpose,const aios_drone *owner);
void rig_release(devices_rig *,aios_allocation,const aios_drone *owner);
/* Begins and submits work of that duration on the queue of a device. */
aios_operation rig_work(devices_rig *,uint32_t device,uint64_t duration,const aios_operation_spec *);
/* Queues, devices and simulation go; checks that nothing is left and nobody was hurt. */
void rig_devices_shut(devices_rig *);
#endif
