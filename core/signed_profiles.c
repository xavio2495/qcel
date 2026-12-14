#include "signed_profiles.h"
#include <string.h>

static int b64val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int qcel_sp_b64(const char *s, size_t n, uint8_t *out, size_t cap, size_t *got)
{
    size_t i, o = 0, pad = 0;

    if (!s || !out || !got) return QCEL_SP_E_ARG;
    if (n == 0 || n % 4 != 0) return QCEL_SP_E_B64;
    if (s[n - 1] == '=') pad = s[n - 2] == '=' ? 2 : 1;
    for (i = 0; i < n; i += 4) {
        int v[4];
        unsigned k, last = i + 4 == n;
        size_t nb;
        uint32_t w;
        for (k = 0; k < 4; k++) {
            if (last && k >= 4 - pad) { if (s[i + k] != '=') return QCEL_SP_E_B64; v[k] = 0; continue; }
            v[k] = b64val(s[i + k]);
            if (v[k] < 0) return QCEL_SP_E_B64;           /* also catches an '=' in the middle */
        }
        w = (uint32_t)v[0] << 18 | (uint32_t)v[1] << 12 | (uint32_t)v[2] << 6 | (uint32_t)v[3];
        if (last && pad == 2 && (w & 0xffff)) return QCEL_SP_E_B64;    /* unused bits must be zero: one text per value */
        if (last && pad == 1 && (w & 0xff)) return QCEL_SP_E_B64;
        nb = last ? 3 - pad : 3;
        if (o + nb > cap) return QCEL_SP_E_B64;
        out[o++] = (uint8_t)(w >> 16);
        if (nb >= 2) out[o++] = (uint8_t)(w >> 8);
        if (nb == 3) out[o++] = (uint8_t)w;
    }
    *got = o;
    return QCEL_SP_OK;
}

int qcel_sp_parse_version(const char *s, size_t n, uint64_t *v)
{
    size_t i;
    uint64_t acc = 0;
    if (n == 0 || n > 20) return QCEL_SP_E_VERSION;
    if (s[0] == '0') return QCEL_SP_E_VERSION;            /* no leading zero, and zero is not a version */
    for (i = 0; i < n; i++) {
        unsigned d;
        if (s[i] < '0' || s[i] > '9') return QCEL_SP_E_VERSION;
        d = (unsigned)(s[i] - '0');
        if (acc > (UINT64_MAX - d) / 10) return QCEL_SP_E_VERSION;
        acc = acc * 10 + d;
    }
    *v = acc;
    return QCEL_SP_OK;
}

/* The line that ends at buf[end] (a newline) starts after the previous newline, or at 0. */
static size_t line_start(const char *buf, size_t end)
{
    while (end > 0 && buf[end - 1] != '\n') end--;
    return end;
}

int qcel_sp_parse(const char *buf, size_t len, const char **body, size_t *body_len, uint64_t *version, uint8_t sig[QCEL_SP_SIG_LEN])
{
    size_t i, l3, l2, l1, got;
    uint64_t v;
    int rc;

    if (!buf || !body || !body_len || !version || !sig) return QCEL_SP_E_ARG;
    if (len > QCEL_SP_MAX_FILE) return QCEL_SP_E_TOOBIG;
    for (i = 0; i < len; i++)
        if (buf[i] == '\0' || ((unsigned char)buf[i] < 0x20 && buf[i] != '\n' && buf[i] != '\t') || (unsigned char)buf[i] >= 0x80)
            return QCEL_SP_E_NUL;
    if (len < 1 || buf[len - 1] != '\n') return QCEL_SP_E_TRAILER;
    l3 = line_start(buf, len - 1);                         /* "#sig ..." */
    if (l3 == 0) return QCEL_SP_E_TRAILER;
    l2 = line_start(buf, l3 - 1);                          /* "#version ..." */
    if (l2 == 0) return QCEL_SP_E_TRAILER;
    l1 = line_start(buf, l2 - 1);                          /* "#qcel-sig v1" */
    if (l2 - l1 != 13 || memcmp(buf + l1, "#qcel-sig v1\n", 13) != 0) return QCEL_SP_E_TRAILER;
    if (l3 - l2 < 10 || memcmp(buf + l2, "#version ", 9) != 0) return QCEL_SP_E_TRAILER;
    if (len - l3 < 5 || memcmp(buf + l3, "#sig ", 5) != 0) return QCEL_SP_E_TRAILER;      /* a different third line, or extra lines */
    if (len - l3 != 5 + 88 + 1) return QCEL_SP_E_SIG;
    if ((rc = qcel_sp_parse_version(buf + l2 + 9, l3 - l2 - 10, &v)) != 0) return rc;
    if (qcel_sp_b64(buf + l3 + 5, 88, sig, QCEL_SP_SIG_LEN, &got) != 0 || got != QCEL_SP_SIG_LEN) return QCEL_SP_E_SIG;
    /* no trailer-looking line may sit inside the body: the first marker must be the one we found */
    for (i = 0; i + 12 <= l1; i++)
        if ((i == 0 || buf[i - 1] == '\n') && memcmp(buf + i, "#qcel-sig v1", 12) == 0) return QCEL_SP_E_TRAILER;
    *body = buf;
    *body_len = l1;
    *version = v;
    return QCEL_SP_OK;
}

size_t qcel_sp_message(const char *body, size_t body_len, uint64_t version, uint8_t *out, size_t cap)
{
    size_t pl = sizeof QCEL_SP_PREFIX - 1, i;
    if (!out || (!body && body_len) || body_len > QCEL_SP_MAX_FILE || cap < pl + 8 + body_len) return 0;
    memcpy(out, QCEL_SP_PREFIX, pl);
    for (i = 0; i < 8; i++) out[pl + i] = (uint8_t)(version >> (56 - 8 * i));
    if (body_len) memcpy(out + pl + 8, body, body_len);
    return pl + 8 + body_len;
}

static void b64enc(const uint8_t *in, size_t n, char *out)
{
    static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i, o = 0;
    for (i = 0; i < n; i += 3) {
        uint32_t w = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = a[w >> 18 & 63];
        out[o++] = a[w >> 12 & 63];
        out[o++] = i + 1 < n ? a[w >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? a[w & 63] : '=';
    }
}

size_t qcel_sp_format(const char *body, size_t body_len, uint64_t version, const uint8_t sig[QCEL_SP_SIG_LEN], char *out, size_t cap)
{
    char ver[24], b64[88];
    size_t i, o, vl = 0;
    uint64_t v = version;

    if (!out || !sig || (!body && body_len) || version == 0 || body_len > QCEL_SP_MAX_FILE) return 0; /* the length is checked before the body is touched */
    if (body_len && body[body_len - 1] != '\n') return 0;
    for (i = 0; i < body_len; i++) if (body[i] == '\0') return 0;
    while (v) { ver[vl++] = (char)('0' + v % 10); v /= 10; }
    for (i = 0; i < vl / 2; i++) { char t = ver[i]; ver[i] = ver[vl - 1 - i]; ver[vl - 1 - i] = t; }
    b64enc(sig, QCEL_SP_SIG_LEN, b64);
    o = body_len + 13 + 9 + vl + 1 + 5 + 88 + 1;
    if (o > cap || o > QCEL_SP_MAX_FILE) return 0;
    o = 0;
    if (body_len) memcpy(out, body, body_len);
    o = body_len;
    memcpy(out + o, "#qcel-sig v1\n#version ", 22); o += 22;
    memcpy(out + o, ver, vl); o += vl;
    out[o++] = '\n';
    memcpy(out + o, "#sig ", 5); o += 5;
    memcpy(out + o, b64, 88); o += 88;
    out[o++] = '\n';
    return o;
}
