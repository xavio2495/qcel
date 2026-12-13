#ifndef QCEL_HW_H
#define QCEL_HW_H

/* The device-neutral half (PCI, interrupts, DMA memory, logging) is the corral library, shared with every other confined driver. */
#include "../../confine/qnx/corral.h"

/* The server's own logging names; the corral library does the work. */
void qcel_log_init(void);
void qcel_log(int severity, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#endif
