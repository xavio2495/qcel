/* Strict number parsing for command lines: digits only (or 0x hex), whole string, within [lo, hi]. */
#ifndef QNUM_H
#define QNUM_H

#include <errno.h>
#include <stdlib.h>

/* Returns 0 and sets *out, or -1 for an empty string, a sign, a space, trailing text, overflow or a value outside the range. */
static inline int qnum(const char *s, unsigned long long lo, unsigned long long hi, unsigned long long *out)
{
    char *end = NULL;
    unsigned long long v;
    if (!s || !*s || *s < '0' || *s > '9') return -1;
    errno = 0;
    v = strtoull(s, &end, 0);
    if (errno != 0 || !end || *end != '\0' || v < lo || v > hi) return -1;
    *out = v;
    return 0;
}

#endif
