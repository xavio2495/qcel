/* cpuinfo has no QNX support: cpuinfo_initialize() always fails there, so ruy never trusts the feature table. The table is still
 * referenced, so it is defined here with every extension absent; TFLite then runs its baseline x86-64 kernels. */
#include <cpuinfo.h>

struct cpuinfo_x86_isa cpuinfo_isa;
