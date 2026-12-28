#ifndef AIOSCTL_INVENTORY_H
#define AIOSCTL_INVENTORY_H
#include "aios/inventory.h"
/* Exit status; 2 for wrong usage, which they do not print. */
int ctl_inventory(int n,char **a);
int ctl_reconcile(int n,char **a);
/* The same with another way to look at the machine, which returns an AIOS status. A file: the plan
   in place of the one of the system. A root: where the system is, for the machine and for its files. */
int ctl_judge(const char *file,const char *root,int (*scan)(const char *root,aios_inventory **g));
#endif
