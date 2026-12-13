#include "stamp.h"
#include "sha256.h"
#include <stdio.h>
#include <string.h>

#define HEADER "qcel-stamp v1\n"
#define MAX_LINE 160u
#define MAX_LINES 64u

static int put(char *buf, size_t cap, size_t *len, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static int put(char *buf, size_t cap, size_t *len, const char *fmt, ...)
{
    __builtin_va_list ap;
    int n;

    __builtin_va_start(ap, fmt);
    n = vsnprintf(buf + *len, cap - *len, fmt, ap);
    __builtin_va_end(ap);
    if (n < 0 || (size_t)n >= cap - *len) return QCEL_STAMP_E_FULL;
    *len += (size_t)n;
    return 0;
}

int qcel_stamp_render(const qcel_manifest *m, const qcel_plan *p, char *buf, size_t cap)
{
    size_t len = 0;
    unsigned i;
    char hex[65];
    int rc;

    if (!m || !p || !buf || cap < 2) return QCEL_STAMP_E_ARG;
    buf[0] = '\0';
    if ((rc = put(buf, cap, &len, HEADER)) || (rc = put(buf, cap, &len, "device %s\n", m->pci)) ||
        (rc = put(buf, cap, &len, "path %s\n", m->path)) || (rc = put(buf, cap, &len, "type %s\n", m->secpol_type))) return rc;
    for (i = 0; i < p->n; i++) {
        const qcel_ability_op *o = &p->op[i];
        if (o->kind == QCEL_AB_MEM_PHYS) rc = put(buf, cap, &len, "mem_phys %#llx %#llx\n", (unsigned long long)o->start, (unsigned long long)o->end);
        else if (o->kind == QCEL_AB_INTERRUPT) rc = put(buf, cap, &len, "interrupt %llu %llu\n", (unsigned long long)o->start, (unsigned long long)o->end);
        else if (o->kind == QCEL_AB_PRIORITY) rc = put(buf, cap, &len, "priority %llu %llu\n", (unsigned long long)o->start, (unsigned long long)o->end);
        else rc = put(buf, cap, &len, "ability %s\n", o->name);
        if (rc) return rc;
    }
    qcel_sha256_hex(buf, len, hex);
    if ((rc = put(buf, cap, &len, "digest %s\n", hex))) return rc;
    return (int)len;
}

/* Every line is printable ASCII ending in a newline; a bounded number of bounded lines; the last is "digest <64 hex>" and nothing follows. */
static int parse(const char *s, size_t n, size_t *body_len)
{
    size_t i, line_start = 0, lines = 0, digest_at = 0;
    int have_digest = 0;
    char hex[65];

    if (n > QCEL_STAMP_MAX) return QCEL_STAMP_E_TOOBIG;
    if (n < sizeof(HEADER) - 1 || memcmp(s, HEADER, sizeof(HEADER) - 1) != 0) return QCEL_STAMP_E_FORMAT;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (have_digest) return QCEL_STAMP_E_FORMAT;                       /* text after the digest line */
        if (c == '\n') {
            if (i == line_start || ++lines > MAX_LINES) return QCEL_STAMP_E_FORMAT;
            if (i - line_start == 7 + 64 && memcmp(s + line_start, "digest ", 7) == 0) { have_digest = 1; digest_at = line_start; }
            line_start = i + 1;
        } else if (c < 0x20 || c > 0x7e || i - line_start >= MAX_LINE) {
            return QCEL_STAMP_E_FORMAT;
        }
    }
    if (!have_digest || line_start != n) return QCEL_STAMP_E_FORMAT;
    qcel_sha256_hex(s, digest_at, hex);
    if (memcmp(hex, s + digest_at + 7, 64) != 0) return QCEL_STAMP_E_DIGEST;
    *body_len = digest_at;
    return QCEL_STAMP_OK;
}

int qcel_stamp_check(const char *stored, size_t n, const char *live)
{
    size_t body;
    int rc;

    if (!stored || !live) return QCEL_STAMP_E_ARG;
    if ((rc = parse(stored, n, &body)) != 0) return rc;
    return strlen(live) == n && memcmp(stored, live, n) == 0 ? QCEL_STAMP_OK : QCEL_STAMP_E_MISMATCH;
}

const char *qcel_stamp_why(int code)
{
    switch (code) {
    case QCEL_STAMP_OK: return "ok";
    case QCEL_STAMP_E_TOOBIG: return "the stamp is too big";
    case QCEL_STAMP_E_FORMAT: return "the stamp is malformed";
    case QCEL_STAMP_E_DIGEST: return "the stamp's digest does not match its contents";
    case QCEL_STAMP_E_MISMATCH: return "the stamp is for different facts than the device has now";
    default: return "the stamp could not be checked";
    }
}
