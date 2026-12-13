#define _POSIX_C_SOURCE 200809L
#include "profset.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../core/signed_profiles.h"

static int fail(char *why, size_t cap, int code, const char *fmt, const char *a)
{
    if (why && cap) snprintf(why, cap, fmt, a);
    return code;
}

/* Reads a whole small file; *len > max means "too big". Returns 0 or an errno value. */
static int slurp(const char *path, char *buf, size_t max, size_t *len)
{
    int fd = open(path, O_RDONLY);
    ssize_t n;
    size_t got = 0;

    if (fd < 0) return errno;
    while (got <= max && (n = read(fd, buf + got, max + 1 - got)) > 0) got += (size_t)n;
    if (n < 0) { int e = errno; close(fd); return e; }
    close(fd);
    *len = got;
    return 0;
}

static int unhex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

int qcel_ps_last_state(const char *path, uint64_t *version, uint8_t digest[QCEL_SP_SIG_LEN], int *has_digest)
{
    struct stat st;
    char buf[32 + 2 * QCEL_SP_SIG_LEN];
    int fd = open(path, O_RDONLY);
    ssize_t n;
    uint64_t v = 0;
    size_t i, e;

    *version = 0;
    *has_digest = 0;
    if (fd < 0) return errno == ENOENT ? 0 : QCEL_PS_E_STATE;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077)) { close(fd); return QCEL_PS_E_STATE; }
    n = read(fd, buf, sizeof buf);
    close(fd);
    if (n < 2 || (size_t)n >= sizeof buf || buf[n - 1] != '\n') return QCEL_PS_E_STATE;
    for (e = 0; e + 1 < (size_t)n && buf[e] != ' '; e++) ;                   /* e = end of the version digits */
    if (buf[0] == '0' || e > 20) return QCEL_PS_E_STATE;                     /* no leading zero, and zero is never stored */
    for (i = 0; i < e; i++) {
        unsigned d;
        if (buf[i] < '0' || buf[i] > '9') return QCEL_PS_E_STATE;
        d = (unsigned)(buf[i] - '0');
        if (v > (UINT64_MAX - d) / 10) return QCEL_PS_E_STATE;
        v = v * 10 + d;
    }
    if (e + 1 == (size_t)n) { *version = v; return 0; }                      /* version only */
    if ((size_t)n != e + 1 + 2 * QCEL_SP_SIG_LEN + 1) return QCEL_PS_E_STATE;
    for (i = 0; i < QCEL_SP_SIG_LEN; i++) {
        int hi = unhex(buf[e + 1 + 2 * i]), lo = unhex(buf[e + 2 + 2 * i]);
        if (hi < 0 || lo < 0) return QCEL_PS_E_STATE;
        digest[i] = (uint8_t)(hi << 4 | lo);
    }
    *version = v;
    *has_digest = 1;
    return 0;
}

int qcel_ps_last_version(const char *path, uint64_t *version)
{
    uint8_t d[QCEL_SP_SIG_LEN];
    int h;
    return qcel_ps_last_state(path, version, d, &h);
}

static int store(const char *path, uint64_t version, const uint8_t *digest)
{
    char tmp[256], buf[32 + 2 * QCEL_SP_SIG_LEN];
    int fd, len;
    size_t i;

    if (version == 0 || strlen(path) + 5 >= sizeof tmp) return QCEL_PS_E_STATE;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    len = snprintf(buf, sizeof buf, "%llu", (unsigned long long)version);
    if (digest) {
        buf[len++] = ' ';
        for (i = 0; i < QCEL_SP_SIG_LEN; i++) len += snprintf(buf + len, sizeof buf - (size_t)len, "%02x", digest[i]);
    }
    buf[len++] = '\n';
    (void)unlink(tmp);
    fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return QCEL_PS_E_STATE;
    if (write(fd, buf, (size_t)len) != len || fsync(fd) != 0) { close(fd); (void)unlink(tmp); return QCEL_PS_E_STATE; }
    if (close(fd) != 0 || rename(tmp, path) != 0) { (void)unlink(tmp); return QCEL_PS_E_STATE; }
    return 0;
}

int qcel_ps_store_version(const char *path, uint64_t version) { return store(path, version, NULL); }

int qcel_ps_load(const qcel_md_policy *pol, const qcel_modefile *base, qcel_verify_fn verify, qcel_modefile *out, uint64_t *version,
                 char *why, size_t cap)
{
    static char set[QCEL_SP_MAX_FILE + 1];
    static qcel_modefile tmp;
    char keytext[96];
    uint8_t pub[32], sig[QCEL_SP_SIG_LEN], msg[QCEL_SP_MAX_FILE + 32];
    size_t klen = 0, slen = 0, body_len = 0, got = 0, mlen;
    const char *body;
    uint64_t v = 0, last = 0;
    uint8_t last_sig[QCEL_SP_SIG_LEN];
    int has_sig = 0, same = 0;
    unsigned line = 0;
    int rc;

    if (!pol || !base || !verify || !out || !version || !pol->has_profile_set) return fail(why, cap, QCEL_PS_E_ARG, "no signed profile set is configured%s", "");

    rc = slurp(pol->profiles_key, keytext, sizeof keytext - 1, &klen);
    if (rc) return fail(why, cap, QCEL_PS_E_KEY, "cannot read the public key: %s", strerror(rc));
    if (klen > 0 && keytext[klen - 1] == '\n') klen--;                       /* one trailing newline is allowed */
    if (klen >= sizeof keytext - 1 || qcel_sp_b64(keytext, klen, pub, sizeof pub, &got) != 0 || got != sizeof pub)
        return fail(why, cap, QCEL_PS_E_KEY, "the public key is not a 32-byte base64 Ed25519 key%s", "");

    rc = slurp(pol->profiles_set, set, QCEL_SP_MAX_FILE, &slen);
    if (rc) return fail(why, cap, QCEL_PS_E_READ, "cannot read the profile set: %s", strerror(rc));
    rc = qcel_sp_parse(set, slen, &body, &body_len, &v, sig);
    if (rc) {
        const char *what = rc == QCEL_SP_E_TOOBIG ? "too big" : rc == QCEL_SP_E_NUL ? "has control characters" :
                           rc == QCEL_SP_E_VERSION ? "has a bad version" : rc == QCEL_SP_E_SIG ? "has a malformed signature" :
                           "has no valid signature trailer (unsigned?)";
        return fail(why, cap, QCEL_PS_E_FORMAT, "refused: the set %s", what);
    }
    mlen = qcel_sp_message(body, body_len, v, msg, sizeof msg);
    if (mlen == 0) return fail(why, cap, QCEL_PS_E_FORMAT, "refused: the set is too big to check%s", "");
    if (verify(pub, msg, mlen, sig) != 0)
        return fail(why, cap, QCEL_PS_E_SIG, "refused: the signature does not verify (tampered, or signed with another key)%s", "");

    if (qcel_ps_last_state(pol->profiles_state, &last, last_sig, &has_sig) != 0)
        return fail(why, cap, QCEL_PS_E_STATE, "refused: the version store %s is unreadable, corrupt or not root-only", pol->profiles_state);
    /* the same version is accepted only for the very set that was recorded (a signature binds the text and the version),
       so a restart reloads what is on disk and a different text under an old version is still a rollback */
    same = v == last && has_sig && memcmp(sig, last_sig, sizeof sig) == 0;
    if (v <= last && !same) {
        if (why && cap) snprintf(why, cap, "refused: version %llu is not newer than the last accepted version %llu (rollback)", (unsigned long long)v, (unsigned long long)last);
        return QCEL_PS_E_ROLLBACK;
    }

    rc = qcel_modes_load_profiles(base, body, body_len, &tmp, &line);
    if (rc) {
        if (why && cap) snprintf(why, cap, "refused: the signed text is not a valid profile set (error %d at line %u)", rc, line);
        return QCEL_PS_E_BODY;
    }
    /* the version is recorded before the set is accepted: if it cannot be recorded, rollback protection would silently go */
    if (!same && store(pol->profiles_state, v, sig) != 0)
        return fail(why, cap, QCEL_PS_E_STATE, "refused: cannot record the version in %s", pol->profiles_state);
    *out = tmp;
    *version = v;
    if (why && cap) snprintf(why, cap, "accepted version %llu with %u profile(s)", (unsigned long long)v, tmp.n_profiles);
    return QCEL_PS_OK;
}
