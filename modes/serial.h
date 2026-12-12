#ifndef QCEL_MODES_SERIAL_H
#define QCEL_MODES_SERIAL_H

#include <stddef.h>
#include <stdint.h>

/* Lines from the machine-state input (the Flipper Zero, or the host-side test feeder, over a serial line).
   Everything on the wire is hostile: lines are bounded, parsed strictly and rate-limited, and garbage costs
   one counter, never a crash or a stall.

     STATE <token>        the machine reports a state, e.g. "STATE carrying"
     POWER mains|battery  the power source
   Lines end in LF or CRLF. Blank lines are ignored; anything else is counted as bad and dropped. */

#define QCEL_SER_LINE 64          /* longest line, including the terminator; longer ones are discarded whole */
#define QCEL_SER_BURST 8          /* events accepted between two refills */
#define QCEL_SER_ARG 32

enum { QCEL_SER_STATE = 1, QCEL_SER_POWER = 2 };

typedef struct {
    int kind;
    char arg[QCEL_SER_ARG];       /* the state token, or "mains" / "battery" */
} qcel_ser_event;

typedef struct {
    char line[QCEL_SER_LINE];
    unsigned len;
    int discard;                  /* inside an overlong or invalid line, waiting for its end */
    unsigned budget;
    uint64_t n_events, n_bad, n_overlong, n_dropped;
} qcel_ser;

void qcel_ser_init(qcel_ser *s);
/* Called once per tick: gives the input its event budget back. */
void qcel_ser_refill(qcel_ser *s);
/* Consumes n bytes and stores up to max events. Events beyond the budget or beyond max are dropped and counted.
   Splitting the same bytes differently across calls gives the same events. Returns the number stored. */
unsigned qcel_ser_feed(qcel_ser *s, const uint8_t *data, size_t n, qcel_ser_event *out, unsigned max);

#endif
