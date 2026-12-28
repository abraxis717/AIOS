/* The second opinions of aios-topology: what is made of texts. That of system_profiler is
   written from descriptions of its format; none was taken on a Mac here. */
#include "../tools/topology_observe.h"
#include "support/aios_test.h"
#include <stdlib.h>
#include <string.h>

static observed o;
#define CPU(p,k,c) "processor\t: " p "\nmodel name\t: X\nphysical id\t: " k "\ncore id\t\t: " c "\nflags\t\t: fpu\n\n"
static void test_cpuinfo(void) {
    /* Two packages, each with cores 0 and 1; one core with two threads. */
    seen_cpuinfo(&o,CPU("0","0","0") CPU("1","0","1") CPU("2","1","0") CPU("3","1","1") CPU("4","0","0"));
    CHECK(!o.processors.missing && o.processors.value==5 && o.packages.value==2 && !o.cores.missing && o.cores.value==4);
    /* ARM names neither: nothing is made up. */
    seen_cpuinfo(&o,"processor\t: 0\nBogoMIPS\t: 48.00\n\nprocessor\t: 1\nno colon here\n");
    CHECK(o.processors.value==2 && o.packages.missing && o.cores.missing);
    seen_cpuinfo(&o,CPU("0","0","0") "processor\t: 1\n");CHECK(o.processors.value==2 && o.packages.missing && o.cores.missing);
    seen_cpuinfo(&o,"");CHECK(o.processors.missing);
}
#define ZEROS "\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0"
static void test_bus(void) {
    seen_bus(&o,"0010\t80868a5a\t10" ZEROS "\ti915\n00a3\t808634f0\t0" ZEROS "\n");
    CHECK(!o.no_pci && o.pcis==2 && o.pci[0].place==0x10 && o.pci[0].vendor==0x8086 && o.pci[0].device==0x8a5a && !strcmp(o.pci[0].driver,"i915"));
    CHECK(o.pci[1].place==0xa3 && o.pci[1].device==0x34f0 && !o.pci[1].driver[0]);
    seen_bus(&o,"");CHECK(!o.no_pci && !o.pcis);
    seen_bus(&o,"0010 80868a5a\nwhat\n");CHECK(o.no_pci);
    char *many=malloc((SEEN_PCI+1)*14+1);size_t n=0;
    CHECK(many);
    for(int i=0;i<=SEEN_PCI;i++)n+=(size_t)sprintf(many+n,"%04x\t80861234\n",(unsigned)i);
    seen_bus(&o,many);CHECK(o.no_pci && o.pcis==SEEN_PCI);
    free(many);
}
static void test_profiler(void) {
    seen_profiler(&o,"Graphics/Displays:\n\n    Intel UHD Graphics 630:\n\n      Chipset Model: Intel UHD Graphics 630\n      Type: GPU\n      Bus: Built-In\n"
        "      Vendor: Intel\n      Device ID: 0x3e9b\n\n    Radeon Pro 5300M:\n\n      Chipset Model: AMD Radeon Pro 5300M\n      Bus: PCIe\n      Vendor: AMD (0x1002)\n"
        "      Device ID: 0x7340\n      Displays:\n        Color LCD:\n          Resolution: 3072 x 1920 Retina\n          Main Display: Yes\n");
    CHECK(o.gpus.value==2 && o.displays.value==1 && o.gpu_models==2 && !o.no_gpu_models);
    CHECK(o.gpu[0].vendor==0 && o.gpu[0].device==0x3e9b && o.gpu[1].vendor==0x1002 && o.gpu[1].device==0x7340);
    seen_profiler(&o,"      Chipset Model: Apple M1\n      Total Number of Cores: 8\n      Vendor: Apple (0x106b)\n");
    CHECK(o.gpus.value==1 && !o.displays.missing && !o.displays.value && !o.gpu_models && o.no_gpu_models);
    seen_profiler(&o,"");CHECK(o.gpus.missing && o.displays.missing && o.no_gpu_models);
    char t[SEEN_GPUS*30*2+1];size_t n=0;
    for(int i=0;i<SEEN_GPUS*2;i++)n+=(size_t)sprintf(t+n,"Device ID: 0x%04x\n",(unsigned)i);
    seen_profiler(&o,t);CHECK(o.gpu_models==SEEN_GPUS);
}
static void test_noise(void) {
    unsigned long seed=7;char t[600];
    static const char letters[]="0123456789abcdef \t:\n()xDeviceChipsetprocessor";
    for(int i=0;i<20000;i++) {
        size_t n=(size_t)(i%(int)(sizeof(t)-1));
        for(size_t k=0;k<n;k++){seed=seed*1103515245ul+12345;t[k]=letters[(seed>>16)%(sizeof(letters)-1)];}
        t[n]=0;
        seen_cpuinfo(&o,t);seen_bus(&o,t);seen_profiler(&o,t);
        CHECK(o.pcis<=SEEN_PCI && o.gpu_models<=SEEN_GPUS);
    }
}
static void test_this_machine(void) {
    observe(&o,NULL,-1);
    CHECK(o.evidence && (o.processors.missing || o.processors.value) && (o.allowed.missing || o.allowed.value));
    CHECK(o.no_caches?!o.caches:o.caches>0);
    observe(&o,"/nowhere",0);
    CHECK(!strcmp(o.evidence,"recorded") && o.processors.missing && o.no_pci && o.units.missing && o.allowed.missing && o.no_caches);
}
int main(void){test_cpuinfo();test_bus();test_profiler();test_noise();test_this_machine();SUITE_END("topology_observe");return 0;}
