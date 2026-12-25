/* Between the parts of an instance; not exported. */
#ifndef AIOS_SERVICE_PARTS_H
#define AIOS_SERVICE_PARTS_H
#include "aios/diagnostics.h"
#include "aios/topology.h"
/* Shown in the snapshots from now on; outlives the diagnostics. */
void aios_diagnostics_show_placement(aios_diagnostics *,const aios_placement *);
#endif
