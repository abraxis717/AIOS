/* The rig with the Linux adapter for processes and the guest program: real processes, on
   the real clock. */
#ifndef AIOS_TEST_PROCESS_RIG_H
#define AIOS_TEST_PROCESS_RIG_H
#include "aios/process.h"
#include "test_rig.h"

typedef struct {
    rig g;
    aios_processes *p;
    aios_workloads *t;
} process_rig;
/* The program: AIOS_GUEST of the environment, or the one built with the tests. */
const char *guest(void);
/* group NULL: without containment. */
void rig_processes_open(process_rig *,const char *group,uint32_t capacity,uint32_t lanes);
void rig_processes_shut(process_rig *);
/* "guest", 64 MiB, one link of 1..4092 bytes, ready by "READY", 10 s, stops by input. */
aios_workload_spec guest_spec(void);
/* guest WHAT [NUMBER], with the links on 3,4 and 5,6. Valid until the next call. */
const aios_launch *guest_launch(const char *what,const char *number,uint32_t links);
int guest_start(process_rig *,const aios_workload_spec *,const aios_launch *,aios_workload *);
aios_workload guest_running(process_rig *,const aios_workload_spec *,const char *what,const char *number);
/* One step, and then until something happens, at most 20 ms. */
void guest_step(process_rig *,aios_workload);
aios_workload_snapshot guest_look(process_rig *,aios_workload);
/* Steps and waits until it is in this state; fails after a limit, or in another final one. */
aios_workload_snapshot guest_until(process_rig *,aios_workload,uint32_t state);
/* Over in whatever way, and given back. */
aios_workload_snapshot guest_over(process_rig *,aios_workload);
/* What it has written. */
const char *guest_said(process_rig *,aios_workload,uint32_t stream);
uint32_t open_descriptors(void);
uint32_t children(void);
#endif
