#include "facts.h"
#include <string.h>

static int is_ws(char c) { return c == ' ' || c == '\t'; }

/* Strict unsigned: decimal without leading zeros, or 0x hex; no sign, no overflow. */
static int num(const char **pp, uint64_t *v)
{
    const char *p = *pp;
    uint64_t r = 0;
    unsigned digits = 0, base = 10;

    if (p[0] == '0' && p[1] == 'x') { base = 16; p += 2; }
    else if (p[0] == '0' && p[1] >= '0' && p[1] <= '9') return -1;
    for (;; p++, digits++) {
        int d;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (base == 16 && *p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
        else if (base == 16 && *p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
        else break;
        if (r > (UINT64_MAX - (uint64_t)d) / base) return -1;
        r = r * base + (uint64_t)d;
    }
    if (!digits) return -1;
    *v = r;
    *pp = p;
    return 0;
}

static int sep(const char **pp)
{
    const char *p = *pp;
    if (!is_ws(*p)) return -1;
    while (is_ws(*p)) p++;
    *pp = p;
    return 0;
}

static int line_ok(const char *p)
{
    while (is_ws(*p)) p++;
    return *p == '\0' || *p == '#';
}

static void fail_init(qcel_pci_facts *out)
{
    memset(out, 0, sizeof *out);
}

int qcel_facts_parse(const char *buf, size_t len, qcel_pci_facts *out, unsigned *err_line)
{
    qcel_pci_facts f;
    uint8_t bar_seen = 0;
    uint32_t irq_seen = 0;
    int ecam_seen = 0, func_seen = 0;
    unsigned line = 0, i;
    size_t pos = 0;
    int rc = QCEL_FACTS_OK;

    if (err_line) *err_line = 0;
    if (!out) return QCEL_FACTS_E_ARG;
    fail_init(out);
    if (!buf && len) return QCEL_FACTS_E_ARG;
    if (len > QCEL_FACTS_MAX_FILE) return QCEL_FACTS_E_TOOBIG;
    memset(&f, 0, sizeof f);
    for (i = 0; i < QCEL_PLAN_MAX_IRQ; i++) f.irq[i] = -1;

    while (pos < len && !rc) {
        char t[QCEL_FACTS_MAX_LINE + 1];
        const char *p = t;
        size_t n = 0;
        uint64_t a, b, c;

        while (pos + n < len && buf[pos + n] != '\n') n++;
        line++;
        if (n > QCEL_FACTS_MAX_LINE) { rc = QCEL_FACTS_E_LINE; break; }
        for (i = 0; i < n; i++) {
            unsigned char ch = (unsigned char)buf[pos + i];
            if (ch >= 0x80 || (ch < 0x20 && ch != '\t')) { rc = QCEL_FACTS_E_CHAR; break; }
            t[i] = (char)ch;
        }
        if (rc) break;
        t[n] = '\0';
        pos += n + 1;

        while (is_ws(*p)) p++;
        if (*p == '\0' || *p == '#') continue;
        if (strncmp(p, "bar", 3) == 0 && is_ws(p[3])) {
            p += 3;
            if (sep(&p) || num(&p, &a) || sep(&p) || num(&p, &b) || sep(&p) || num(&p, &c) || !line_ok(p)) { rc = QCEL_FACTS_E_SYNTAX; break; }
            if (a >= QCEL_MF_MAX_BARS || b == 0 || c == 0) { rc = QCEL_FACTS_E_VALUE; break; }
            if (bar_seen & (1u << a)) { rc = QCEL_FACTS_E_DUP; break; }
            bar_seen = (uint8_t)(bar_seen | (1u << a));
            f.bar[a].base = b;
            f.bar[a].size = c;
        } else if (strncmp(p, "irq", 3) == 0 && is_ws(p[3])) {
            p += 3;
            if (sep(&p) || num(&p, &a) || sep(&p) || num(&p, &b) || !line_ok(p)) { rc = QCEL_FACTS_E_SYNTAX; break; }
            if (a >= QCEL_PLAN_MAX_IRQ || b > INT32_MAX) { rc = QCEL_FACTS_E_VALUE; break; }
            if (irq_seen & (1u << a)) { rc = QCEL_FACTS_E_DUP; break; }
            irq_seen |= 1u << a;
            f.irq[a] = (int32_t)b;
            if (a >= f.n_irq) f.n_irq = (uint8_t)(a + 1);
        } else if (strncmp(p, "ecam", 4) == 0 && is_ws(p[4])) {
            p += 4;
            if (sep(&p) || num(&p, &a) || !line_ok(p)) { rc = QCEL_FACTS_E_SYNTAX; break; }
            if (a == 0) { rc = QCEL_FACTS_E_VALUE; break; }
            if (ecam_seen) { rc = QCEL_FACTS_E_DUP; break; }
            ecam_seen = 1;
            f.ecam_base = a;
        } else if (strncmp(p, "function", 8) == 0 && is_ws(p[8])) {
            p += 8;
            if (sep(&p) || num(&p, &a) || sep(&p) || num(&p, &b) || sep(&p) || num(&p, &c) || !line_ok(p)) { rc = QCEL_FACTS_E_SYNTAX; break; }
            if (a > 255 || b > 31 || c > 7) { rc = QCEL_FACTS_E_VALUE; break; }
            if (func_seen) { rc = QCEL_FACTS_E_DUP; break; }
            func_seen = 1;
            f.bus = (uint8_t)a; f.dev = (uint8_t)b; f.func = (uint8_t)c;
        } else {
            rc = QCEL_FACTS_E_KEY;
        }
    }
    if (rc) {
        if (err_line) *err_line = line;
        return rc;
    }
    *out = f;
    return QCEL_FACTS_OK;
}
