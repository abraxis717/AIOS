#include "host_math.h"

double aios_host_busy_cores(uint64_t delta_busy,uint64_t delta_total,uint32_t cpus) {
    if(!delta_total || !cpus)return 0.0;
    if(delta_busy>delta_total)delta_busy=delta_total;
    return (double)delta_busy/(double)delta_total*(double)cpus;
}
double aios_host_external_cores(double busy,double self,uint32_t cpus,
                                double capacity,double group) {
    double others=busy-self;
    if(!(others>0.0))others=0.0;
    double idle_for_us=(double)cpus-others;
    if(!(idle_for_us>0.0))idle_for_us=0.0;
    if(idle_for_us>capacity)idle_for_us=capacity;
    double external=capacity-idle_for_us;
    if(group>external)external=group;
    if(external>capacity)external=capacity;
    return external>0.0?external:0.0;
}
uint64_t aios_host_sat_add(uint64_t a,uint64_t b) {return a>UINT64_MAX-b?UINT64_MAX:a+b;}
uint64_t aios_host_sat_mul(uint64_t a,uint64_t b) {
    return b && a>UINT64_MAX/b?UINT64_MAX:a*b;
}
