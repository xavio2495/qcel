#include "serial.h"
#include "modefile.h"
#include <string.h>

void qcel_ser_init(qcel_ser *s)
{
    memset(s, 0, sizeof *s);
    s->budget = QCEL_SER_BURST;
}

void qcel_ser_refill(qcel_ser *s)
{
    s->budget = QCEL_SER_BURST;
}

/* One complete line without its terminator. Returns 1 and fills *ev for a valid command, 0 otherwise. */
static int parse_line(const char *l, size_t n, qcel_ser_event *ev)
{
    size_t i;
    const char *arg;
    for (i = 0; i < n; i++)
        if ((unsigned char)l[i] < 0x20 || (unsigned char)l[i] > 0x7e) return 0;   /* control, NUL, non-ASCII */
    if (n > 6 && !memcmp(l, "STATE ", 6)) {
        char tok[QCEL_SER_ARG];
        arg = l + 6;
        if (n - 6 >= sizeof tok) return 0;
        memcpy(tok, arg, n - 6);
        tok[n - 6] = '\0';
        if (!qcel_modes_token_ok(tok)) return 0;
        ev->kind = QCEL_SER_STATE;
        memcpy(ev->arg, tok, n - 6 + 1);
        return 1;
    }
    if (n == 13 && !memcmp(l, "POWER battery", 13)) { ev->kind = QCEL_SER_POWER; memcpy(ev->arg, "battery", 8); return 1; }
    if (n == 11 && !memcmp(l, "POWER mains", 11)) { ev->kind = QCEL_SER_POWER; memcpy(ev->arg, "mains", 6); return 1; }
    return 0;
}

unsigned qcel_ser_feed(qcel_ser *s, const uint8_t *data, size_t n, qcel_ser_event *out, unsigned max)
{
    unsigned got = 0;
    size_t i;

    for (i = 0; i < n; i++) {
        uint8_t b = data[i];
        if (b == '\n') {
            size_t len = s->len;
            if (!s->discard) {
                qcel_ser_event ev;
                if (len && s->line[len - 1] == '\r') len--;
                if (len == 0) {
                    /* blank line */
                } else if (!parse_line(s->line, len, &ev)) {
                    s->n_bad++;
                } else if (s->budget == 0 || got >= max) {
                    s->n_dropped++;
                } else {
                    s->budget--;
                    out[got++] = ev;
                    s->n_events++;
                }
            }
            s->len = 0;
            s->discard = 0;
            continue;
        }
        if (s->discard) continue;
        if (s->len + 1 >= QCEL_SER_LINE) {         /* no room for the terminator: this line is too long */
            s->discard = 1;
            s->len = 0;
            s->n_overlong++;
            continue;
        }
        s->line[s->len++] = (char)b;
    }
    return got;
}
