#include "hw.h"
#include <stdarg.h>

void qcel_log_init(void) { corral_log_init("qcel", "server", "qcel"); }

void qcel_log(int severity, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    corral_vlog(severity, fmt, ap);
    va_end(ap);
}
