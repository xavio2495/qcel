#ifndef QCEL_MODES_KNOBS_H
#define QCEL_MODES_KNOBS_H

#include <stddef.h>
#include "../modefile.h"

/* The knobs the daemon turns itself (the accelerator ones belong to the server): the scheduling of named
   processes, and the CPU operating point. Each knob reports whether it was applied, and if not, why. A knob that
   cannot be applied is never an error that stops a mode switch: it is shown to the operator. */

#define QCEL_KNOB_LINES 24
#define QCEL_KNOB_TEXT 256

typedef struct {
    char text[QCEL_KNOB_TEXT];    /* one line, no newline: "sched perception priority: applied (...)" */
} qcel_knob_line;

typedef struct {
    qcel_knob_line line[QCEL_KNOB_LINES];
    unsigned n;
} qcel_knob_report;

/* Applies the mode's sched entries to every process whose executable is called that, and notes the CPU side. */
void qcel_knobs_apply(const qcel_mode *m, qcel_knob_report *rep);

/* Renders a report, one line each. Returns the length, or -1 if cap is too small. */
int qcel_knobs_render(const qcel_knob_report *rep, char *buf, size_t cap);

#endif
