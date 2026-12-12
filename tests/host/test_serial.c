#include "../../modes/serial.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

static unsigned feed_str(qcel_ser *s, const char *t, qcel_ser_event *ev, unsigned max)
{
    return qcel_ser_feed(s, (const uint8_t *)t, strlen(t), ev, max);
}

static void basics(void)
{
    qcel_ser s;
    qcel_ser_event ev[16];
    unsigned n;

    qcel_ser_init(&s);
    n = feed_str(&s, "STATE carrying\nPOWER battery\r\nPOWER mains\n\n\r\nSTATE idle-1_x\n", ev, 16);
    CHECK(n == 4 && ev[0].kind == QCEL_SER_STATE && !strcmp(ev[0].arg, "carrying") && ev[1].kind == QCEL_SER_POWER && !strcmp(ev[1].arg, "battery") &&
          !strcmp(ev[2].arg, "mains") && !strcmp(ev[3].arg, "idle-1_x") && s.n_bad == 0 && s.n_events == 4);
    /* each of these is one bad line and no event */
    {
        static const char *bad[] = {
            "STATE\n", "STATE \n", "STATE Carrying\n", "STATE two words\n", "state carrying\n", "STATE carrying \n", "POWER solar\n",
            "POWER  mains\n", "POWER Mains\n", "HELLO\n", "STATE a\tb\n", "STATE a\x01\n", "STATE \xc3\xa9\n", "STATE a\0b\n", "  STATE x\n",
            "STATE 123456789012345678901234567890123\n", "!\n", "\x1b[A\n",
        };
        unsigned i;
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            qcel_ser_init(&s);
            n = qcel_ser_feed(&s, (const uint8_t *)bad[i], strlen(bad[i]) + (i == 13 ? 4 : 0), ev, 16);
            if (n != 0 || s.n_bad != 1) { printf("case %u produced %u events, %llu bad\n", i, n, (unsigned long long)s.n_bad); exit(1); }
        }
    }
    /* a partial line waits for its end; an overlong one is dropped whole, and what follows still works */
    qcel_ser_init(&s);
    CHECK(feed_str(&s, "STATE car", ev, 16) == 0 && feed_str(&s, "rying\n", ev, 16) == 1 && !strcmp(ev[0].arg, "carrying"));
    {
        char big[300];
        memset(big, 'a', sizeof big);
        memcpy(big, "STATE ", 6);
        big[250] = '\n';
        big[251] = '\0';
        qcel_ser_init(&s);
        CHECK(feed_str(&s, big, ev, 16) == 0 && s.n_overlong == 1 && s.n_bad == 0);
        CHECK(feed_str(&s, "STATE ok\n", ev, 16) == 1);
        /* exactly the longest allowed line passes, one more does not */
        memset(big, 'a', sizeof big);
        memcpy(big, "STATE ", 6);
        big[6 + 25] = '\n';                                      /* 31-character token: allowed */
        CHECK(qcel_ser_feed(&s, (const uint8_t *)big, 6 + 25 + 1, ev, 16) == 1);
        memset(big, 'x', 70); big[70] = '\n';
        s.n_overlong = 0;
        CHECK(qcel_ser_feed(&s, (const uint8_t *)big, 71, ev, 16) == 0 && s.n_overlong == 1);
    }
    /* a flood of newlines or bytes with no newline never grows anything */
    qcel_ser_init(&s);
    {
        static uint8_t flood[100000];
        memset(flood, 'A', sizeof flood);
        CHECK(qcel_ser_feed(&s, flood, sizeof flood, ev, 16) == 0 && s.len < QCEL_SER_LINE);
        memset(flood, '\n', sizeof flood);
        CHECK(qcel_ser_feed(&s, flood, sizeof flood, ev, 16) == 0);
    }
}

static void budget(void)
{
    qcel_ser s;
    qcel_ser_event ev[64];
    unsigned i, n = 0;
    char t[16 * 16];

    qcel_ser_init(&s);
    t[0] = '\0';
    for (i = 0; i < 20; i++) strcat(t, "STATE up\n");
    n = feed_str(&s, t, ev, 64);
    CHECK(n == QCEL_SER_BURST && s.n_dropped == 20 - QCEL_SER_BURST);          /* a burst beyond the budget is dropped */
    CHECK(feed_str(&s, "STATE up\n", ev, 64) == 0 && s.n_dropped == 21 - QCEL_SER_BURST);
    qcel_ser_refill(&s);
    CHECK(feed_str(&s, "STATE up\n", ev, 64) == 1);
    /* the caller's array limit holds too */
    qcel_ser_init(&s);
    CHECK(feed_str(&s, "STATE a\nSTATE b\nSTATE c\n", ev, 2) == 2 && s.n_dropped == 1);
}

/* the same bytes cut into pieces at random give the same events */
static void chunking(void)
{
    static const char *lines[] = { "STATE carrying\n", "POWER battery\r\n", "junk\n", "STATE idle\n", "\n", "STATE Bad\n", "POWER mains\n" };
    unsigned it;

    for (it = 0; it < 20000; it++) {
        char msg[512];
        size_t n = 0, pos;
        qcel_ser a, b;
        qcel_ser_event ea[64], eb[64];
        unsigned na = 0, nb = 0, k;

        for (k = (unsigned)(rnd() % 6) + 1; k; k--) { const char *l = lines[rnd() % 7]; memcpy(msg + n, l, strlen(l)); n += strlen(l); }
        qcel_ser_init(&a); qcel_ser_init(&b);
        na = qcel_ser_feed(&a, (const uint8_t *)msg, n, ea, 64);
        for (pos = 0; pos < n;) {
            size_t c = (size_t)(rnd() % 5) + 1;
            if (c > n - pos) c = n - pos;
            nb += qcel_ser_feed(&b, (const uint8_t *)msg + pos, c, eb + nb, 64 - nb);
            pos += c;
        }
        CHECK(na == nb && a.n_bad == b.n_bad && a.n_events == b.n_events);
        for (k = 0; k < na; k++) CHECK(ea[k].kind == eb[k].kind && !strcmp(ea[k].arg, eb[k].arg));
    }
}

/* random bytes: nothing crashes, state stays bounded, every event is well formed */
static void noise(void)
{
    qcel_ser s;
    qcel_ser_event ev[8];
    unsigned it;

    qcel_ser_init(&s);
    for (it = 0; it < 200000; it++) {
        uint8_t b[96] = { 0 };
        unsigned i, n, k, got;
        size_t m = (size_t)(rnd() % sizeof b);
        for (i = 0; i < m; i++) b[i] = (rnd() & 3) ? "STATE carryingPOWERbatterymains \r\n"[rnd() % 34] : (uint8_t)rnd();
        got = qcel_ser_feed(&s, b, m, ev, 8);
        CHECK(got <= 8 && s.len < QCEL_SER_LINE);
        for (k = 0; k < got; k++) CHECK(ev[k].kind == QCEL_SER_STATE || ev[k].kind == QCEL_SER_POWER);
        n = it % 5; if (!n) qcel_ser_refill(&s);
    }
}

int main(void)
{
    basics();
    budget();
    chunking();
    noise();
    printf("serial: ok (command table, overlong and flood lines, event budget, 20000 chunkings, 200000 noisy feeds)\n");
    return 0;
}
