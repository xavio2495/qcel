#include "manifest.h"
#include <string.h>

enum { K_PCI, K_BARS, K_IRQ, K_PATH, K_POOL, K_WINDOW, K_CONFINE, K_MAXJOB, K_QDEPTH, K_IST,
       K_MODES, K_SECTYPE, K_ABIL, K_MODE, K_GID, K_CTYPE, K_CUID, K_FHZ, K_STAMP, K_COUNT };
enum { S_NONE, S_DEVICE, S_DMA, S_ACCEL, S_SECURITY };

static const struct { int sec; const char *name; int key; } keys[] = {
    { S_DEVICE, "pci", K_PCI }, { S_DEVICE, "bars", K_BARS }, { S_DEVICE, "irq", K_IRQ },
    { S_DEVICE, "path", K_PATH }, { S_DEVICE, "mode", K_MODE }, { S_DEVICE, "gid", K_GID }, { S_DMA, "pool", K_POOL }, { S_DMA, "window", K_WINDOW },
    { S_DMA, "confine", K_CONFINE }, { S_ACCEL, "max_job_cycles", K_MAXJOB },
    { S_ACCEL, "queue_depth", K_QDEPTH }, { S_ACCEL, "ist_priority", K_IST },
    { S_ACCEL, "allowed_modes", K_MODES }, { S_SECURITY, "secpol_type", K_SECTYPE },
    { S_SECURITY, "abilities", K_ABIL },
    { S_SECURITY, "controller_type", K_CTYPE }, { S_SECURITY, "controller_uid", K_CUID }, { S_ACCEL, "f_nominal_hz", K_FHZ }, { S_SECURITY, "stamp", K_STAMP }
};
#define NKEYS (sizeof keys / sizeof keys[0])
static const char *const sec_names[] = { "", "device", "dma", "accel", "security" };

static int is_ws(char c) { return c == ' ' || c == '\t'; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int hexval(char c)
{
    if (is_digit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static void skip_ws(const char **p) { while (is_ws(**p)) (*p)++; }
/* After a value: only whitespace and an optional comment may remain. */
static int at_end(const char *p) { while (is_ws(*p)) p++; return *p == '\0' || *p == '#'; }
static int is_delim(char c) { return c == '\0' || is_ws(c) || c == ',' || c == ']' || c == '#' || c == '-'; }

/* Strict unsigned: decimal (no leading zeros, "_" only between digits) or 0x hex. */
static int parse_uint(const char **pp, uint64_t *v)
{
    const char *p = *pp;
    uint64_t acc = 0;
    int base = 10, digits = 0, last_us = 0;

    if (p[0] == '0' && p[1] == 'x') { base = 16; p += 2; }
    else if (p[0] == '0' && is_digit(p[1])) return QCEL_MF_E_NUM;
    for (;; p++) {
        int d;
        if (*p == '_') { if (!digits || last_us) return QCEL_MF_E_NUM; last_us = 1; continue; }
        d = base == 16 ? hexval(*p) : (is_digit(*p) ? *p - '0' : -1);
        if (d < 0) break;
        if (acc > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) return QCEL_MF_E_NUM;
        acc = acc * (uint64_t)base + (uint64_t)d;
        digits++; last_us = 0;
    }
    if (!digits || last_us || !is_delim(*p)) return QCEL_MF_E_NUM;
    *v = acc; *pp = p;
    return QCEL_MF_OK;
}

/* "text" without escapes: printable ASCII except quote and backslash. */
static int parse_str(const char **pp, char *dst, size_t cap)
{
    const char *p = *pp;
    size_t n = 0;
    if (*p != '"') return QCEL_MF_E_VALUE;
    for (p++; *p != '"'; p++) {
        if (*p < 0x20 || *p > 0x7e || *p == '\\') return QCEL_MF_E_VALUE; /* also catches end of line */
        if (n + 1 >= cap) return QCEL_MF_E_VALUE;
        dst[n++] = *p;
    }
    dst[n] = '\0';
    *pp = p + 1;
    return QCEL_MF_OK;
}

static int name_ok(const char *s, int allow_upper, int allow_dash)
{
    size_t i;
    if (!*s) return 0;
    for (i = 0; s[i]; i++) {
        char c = s[i];
        int ok = (c >= 'a' && c <= 'z') || c == '_' || (i && is_digit(c)) ||
                 (allow_upper && c >= 'A' && c <= 'Z') || (i && allow_dash && c == '-');
        if (!ok) return 0;
    }
    return 1;
}

static int path_ok(const char *s)
{
    const char *p = s + 1;
    if (s[0] != '/' || !s[1]) return QCEL_MF_E_PATH;
    for (;;) {
        size_t n = 0;
        while (p[n] && p[n] != '/') {
            char c = p[n];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || is_digit(c) || c == '_' || c == '.' || c == '-'))
                return QCEL_MF_E_PATH;
            n++;
        }
        if (n == 0 || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return QCEL_MF_E_PATH;
        if (!p[n]) return QCEL_MF_OK;
        p += n + 1;
    }
}

static int pci_ok(const char *s)
{
    size_t n = strlen(s), i;
    static const char full[] = "hhhh:hh:hh.d", ids[] = "hhhh:hhhh";
    const char *pat = n == 12 ? full : n == 9 ? ids : NULL;
    if (!pat) return 0;
    for (i = 0; i < n; i++) {
        if (pat[i] == 'h' ? hexval(s[i]) < 0 : pat[i] == 'd' ? !(s[i] >= '0' && s[i] <= '7') : s[i] != pat[i]) return 0;
    }
    return 1;
}

/* Reads "[ v, v, ... ]" of strings or numbers; fills via callbacks of the caller by index. */
typedef int (*item_fn)(void *ctx, const char **p);
static int parse_list(const char **pp, unsigned max, unsigned *count, item_fn fn, void *ctx)
{
    const char *p = *pp;
    unsigned n = 0;
    int rc;
    if (*p != '[') return QCEL_MF_E_VALUE;
    p++; skip_ws(&p);
    if (*p == ']') { p++; goto done; }
    for (;;) {
        skip_ws(&p);
        if (n >= max) return QCEL_MF_E_LIST;
        rc = fn(ctx, &p); if (rc) return rc;
        n++;
        skip_ws(&p);
        if (*p == ',') { p++; continue; }
        if (*p == ']') { p++; break; }
        return QCEL_MF_E_SYNTAX;
    }
done:
    *count = n; *pp = p;
    return QCEL_MF_OK;
}

typedef struct { qcel_manifest *m; unsigned n; } list_ctx;

static int item_bar(void *c, const char **p)
{
    list_ctx *l = c; uint64_t v; unsigned i;
    int rc = parse_uint(p, &v);
    if (rc) return rc;
    if (v >= QCEL_MF_MAX_BARS) return QCEL_MF_E_VALUE;
    for (i = 0; i < l->n; i++) if (l->m->bars[i] == v) return QCEL_MF_E_LIST;
    l->m->bars[l->n++] = (uint8_t)v;
    return QCEL_MF_OK;
}

static int item_mode(void *c, const char **p)
{
    list_ctx *l = c; unsigned i;
    char *dst = l->m->modes[l->n];
    int rc = parse_str(p, dst, QCEL_MF_NAME_LEN);
    if (rc) return rc;
    if (!name_ok(dst, 0, 1) || strlen(dst) > 24) return QCEL_MF_E_VALUE;
    for (i = 0; i < l->n; i++) if (!strcmp(l->m->modes[i], dst)) return QCEL_MF_E_LIST;
    l->n++;
    return QCEL_MF_OK;
}

static int item_ability(void *c, const char **p)
{
    list_ctx *l = c; unsigned i;
    char *dst = l->m->abilities[l->n];
    int rc = parse_str(p, dst, QCEL_MF_NAME_LEN);
    if (rc) return rc;
    if (!name_ok(dst, 1, 0)) return QCEL_MF_E_VALUE;
    for (i = 0; i < l->n; i++) if (!strcmp(l->m->abilities[i], dst)) return QCEL_MF_E_LIST;
    l->n++;
    return QCEL_MF_OK;
}

static int set_value(qcel_manifest *m, int key, const char *p)
{
    char tmp[QCEL_MF_PATH_LEN];
    uint64_t v;
    unsigned cnt = 0;
    list_ctx lc;
    int rc;

    lc.m = m; lc.n = 0;
    switch (key) {
    case K_PCI:
        rc = parse_str(&p, tmp, sizeof m->pci); if (rc) return rc;
        if (!pci_ok(tmp)) return QCEL_MF_E_VALUE;
        memcpy(m->pci, tmp, strlen(tmp) + 1); break;
    case K_BARS:
        rc = parse_list(&p, QCEL_MF_MAX_BARS, &cnt, item_bar, &lc); if (rc) return rc;
        if (cnt == 0) return QCEL_MF_E_VALUE;
        m->n_bars = (uint8_t)cnt; break;
    case K_IRQ: {
        const char *q; uint64_t a, b;
        rc = parse_str(&p, tmp, sizeof tmp); if (rc) return rc;
        if (strncmp(tmp, "msi:", 4)) return QCEL_MF_E_VALUE;
        q = tmp + 4;
        rc = parse_uint(&q, &a); if (rc) return rc;
        b = a;
        if (*q == '-') { q++; rc = parse_uint(&q, &b); if (rc) return rc; }
        if (*q || a > b || b > 31) return QCEL_MF_E_VALUE;
        m->irq_first = (uint8_t)a; m->irq_count = (uint8_t)(b - a + 1);
        break; }
    case K_PATH:
        rc = parse_str(&p, m->path, sizeof m->path); if (rc) return rc;
        rc = path_ok(m->path); if (rc) return rc; break;
    case K_MODE: {   /* octal permission bits as a string: "0660" */
        unsigned i, mv = 0;
        size_t n;
        rc = parse_str(&p, tmp, sizeof tmp); if (rc) return rc;
        n = strlen(tmp);
        if (n < 3 || n > 4) return QCEL_MF_E_VALUE;
        for (i = 0; i < n; i++) {
            if (tmp[i] < '0' || tmp[i] > '7') return QCEL_MF_E_VALUE;
            mv = mv * 8 + (unsigned)(tmp[i] - '0');
        }
        if (mv == 0 || mv > 0777) return QCEL_MF_E_VALUE; /* no setuid, setgid or sticky bits */
        m->mode = (uint16_t)mv; break; }
    case K_GID:
        rc = parse_uint(&p, &v); if (rc) return rc;
        if (v > 0xffffffffu) return QCEL_MF_E_VALUE;
        m->gid = (uint32_t)v; break;
    case K_POOL:
        rc = parse_str(&p, m->dma_pool, sizeof m->dma_pool); if (rc) return rc;
        rc = path_ok(m->dma_pool); if (rc) return rc; break;
    case K_WINDOW: {
        const char *q; uint64_t mult; size_t n;
        rc = parse_str(&p, tmp, sizeof tmp); if (rc) return rc;
        n = strlen(tmp);
        if (n < 2) return QCEL_MF_E_VALUE;
        mult = tmp[n - 1] == 'K' ? 1024u : tmp[n - 1] == 'M' ? 1048576u : tmp[n - 1] == 'G' ? 1073741824u : 0;
        if (!mult) return QCEL_MF_E_VALUE;
        tmp[n - 1] = '\0';
        q = tmp;
        rc = parse_uint(&q, &v); if (rc) return rc;
        if (v > UINT64_MAX / mult) return QCEL_MF_E_NUM;
        v *= mult;
        if (v == 0 || v > ((uint64_t)1 << 36) || v % 4096) return QCEL_MF_E_VALUE;
        m->dma_window = v; break; }
    case K_CONFINE:
        rc = parse_str(&p, tmp, sizeof tmp); if (rc) return rc;
        if (!strcmp(tmp, "strict")) m->strict = 1;
        else if (!strcmp(tmp, "open-contexts")) m->strict = 0;
        else if (!strcmp(tmp, "none")) m->confine_none = 1;
        else return QCEL_MF_E_VALUE;
        break;
    case K_MAXJOB:
        rc = parse_uint(&p, &v); if (rc) return rc;
        if (v == 0) return QCEL_MF_E_VALUE;
        m->max_job_cycles = v; break;
    case K_QDEPTH:
        rc = parse_uint(&p, &v); if (rc) return rc;
        if (v < 1 || v > 64) return QCEL_MF_E_VALUE;
        m->queue_depth = (uint32_t)v; break;
    case K_IST:
        rc = parse_uint(&p, &v); if (rc) return rc;
        if (v < 1 || v > 255) return QCEL_MF_E_VALUE;
        m->ist_priority = (uint32_t)v; break;
    case K_MODES:
        rc = parse_list(&p, QCEL_MF_MAX_MODES, &cnt, item_mode, &lc); if (rc) return rc;
        m->n_modes = (uint8_t)cnt; break;
    case K_SECTYPE:
        rc = parse_str(&p, m->secpol_type, sizeof m->secpol_type); if (rc) return rc;
        if (!name_ok(m->secpol_type, 1, 0)) return QCEL_MF_E_VALUE;
        break;
    case K_STAMP:
        rc = parse_str(&p, m->stamp, sizeof m->stamp); if (rc) return rc;
        rc = path_ok(m->stamp); if (rc) return rc; break;
    case K_CTYPE:
        rc = parse_str(&p, m->controller_type, sizeof m->controller_type); if (rc) return rc;
        if (!name_ok(m->controller_type, 1, 0)) return QCEL_MF_E_VALUE;
        break;
    case K_CUID:
        rc = parse_uint(&p, &v); if (rc) return rc;
        if (v > 0xffffffffu) return QCEL_MF_E_VALUE;
        m->controller_uid = (uint32_t)v; m->has_controller_uid = 1; break;
    case K_FHZ:
        rc = parse_uint(&p, &v); if (rc) return rc;
        if (v < 1000 || v > 10000000000ull) return QCEL_MF_E_VALUE;
        m->f_nominal_hz = v; break;
    case K_ABIL:
        rc = parse_list(&p, QCEL_MF_MAX_ABILITIES, &cnt, item_ability, &lc); if (rc) return rc;
        m->n_abilities = (uint8_t)cnt; break;
    default:
        return QCEL_MF_E_KEY;
    }
    return at_end(p) ? QCEL_MF_OK : QCEL_MF_E_SYNTAX;
}

static int parse_line(const char *line, qcel_manifest *m, int *sec, unsigned *seen_keys, unsigned *seen_secs)
{
    const char *p = line;
    char name[32];
    size_t n = 0;
    unsigned i;
    int key = -1;

    skip_ws(&p);
    if (*p == '\0' || *p == '#') return QCEL_MF_OK;
    if (*p == '[') {
        p++;
        while (*p && *p != ']' && n + 1 < sizeof name) name[n++] = *p++;
        name[n] = '\0';
        if (*p != ']') return QCEL_MF_E_SYNTAX;
        p++;
        if (!at_end(p)) return QCEL_MF_E_SYNTAX;
        for (i = 1; i < 5; i++)
            if (!strcmp(name, sec_names[i])) {
                if (*seen_secs & (1u << i)) return QCEL_MF_E_SECTION;
                *seen_secs |= 1u << i; *sec = (int)i;
                if (i == S_ACCEL) m->has_accel = 1;
                return QCEL_MF_OK;
            }
        return QCEL_MF_E_SECTION;
    }
    while (((*p >= 'a' && *p <= 'z') || *p == '_') && n + 1 < sizeof name) name[n++] = *p++;
    name[n] = '\0';
    if (n == 0) return QCEL_MF_E_SYNTAX;
    if (*p && !is_ws(*p) && *p != '=') return QCEL_MF_E_SYNTAX;
    skip_ws(&p);
    if (*p != '=') return QCEL_MF_E_SYNTAX;
    p++; skip_ws(&p);
    if (*sec == S_NONE) return QCEL_MF_E_SECTION;
    for (i = 0; i < NKEYS; i++)
        if (keys[i].sec == *sec && !strcmp(keys[i].name, name)) { key = keys[i].key; break; }
    if (key < 0) return QCEL_MF_E_KEY;
    if (*seen_keys & (1u << key)) return QCEL_MF_E_DUP;
    *seen_keys |= 1u << key;
    return set_value(m, key, p);
}

int qcel_manifest_parse(const char *buf, size_t len, qcel_manifest *out, unsigned *err_line)
{
    static const unsigned required = (1u << K_PCI) | (1u << K_BARS) | (1u << K_IRQ) | (1u << K_PATH) |
        (1u << K_POOL) | (1u << K_WINDOW) | (1u << K_CONFINE) | (1u << K_SECTYPE);
    static const unsigned accel_req = (1u << K_MAXJOB) | (1u << K_QDEPTH) | (1u << K_IST);
    char line[QCEL_MF_MAX_LINE + 1];
    size_t pos = 0;
    unsigned lineno = 0, seen_keys = 0, seen_secs = 0;
    int sec = S_NONE, rc = QCEL_MF_OK;

    if (err_line) *err_line = 0;
    if (!out) return QCEL_MF_E_ARG;
    memset(out, 0, sizeof *out);
    out->mode = 0660;
    out->f_nominal_hz = 1000000000ull;
    if (!buf && len) return QCEL_MF_E_ARG;
    if (len > QCEL_MF_MAX_FILE) return QCEL_MF_E_TOOBIG;

    while (pos < len) {
        size_t n = 0;
        lineno++;
        while (pos < len && buf[pos] != '\n') {
            unsigned char c = (unsigned char)buf[pos];
            if (c == 0) { rc = QCEL_MF_E_NUL; goto fail; }
            if (c >= 0x80 || (c < 0x20 && c != '\t')) { rc = QCEL_MF_E_CHAR; goto fail; }
            if (n >= QCEL_MF_MAX_LINE) { rc = QCEL_MF_E_LINE; goto fail; }
            line[n++] = (char)c; pos++;
        }
        line[n] = '\0';
        pos++; /* newline, or one past the end */
        rc = parse_line(line, out, &sec, &seen_keys, &seen_secs);
        if (rc) goto fail;
    }
    if ((seen_keys & required) != required || (out->has_accel && (seen_keys & accel_req) != accel_req)) {
        lineno = 0; rc = QCEL_MF_E_MISSING; goto fail;
    }
    return QCEL_MF_OK;
fail:
    if (err_line) *err_line = lineno;
    memset(out, 0, sizeof *out);
    return rc;
}
