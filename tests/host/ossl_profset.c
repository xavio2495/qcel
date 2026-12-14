/* The signed profile-set loader against real Ed25519 (OpenSSL), with throwaway keys made at run time: no key is ever
   stored in the repository. Needs libcrypto; the Makefile skips this test when it is not installed. */
#define _POSIX_C_SOURCE 200809L
#include "../../core/signed_profiles.h"
#include "../../modes/profset.h"
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

static char dir[64], kpath[128], spath[128], vpath[128];
static qcel_md_policy pol;
static qcel_modefile base, live;
static char why[256];

typedef struct { EVP_PKEY *k; uint8_t pub[32]; } keypair;

static keypair gen(void)
{
    keypair kp;
    EVP_PKEY_CTX *c = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
    size_t n = 32;
    kp.k = NULL;
    CHECK(c && EVP_PKEY_keygen_init(c) == 1 && EVP_PKEY_keygen(c, &kp.k) == 1);
    CHECK(EVP_PKEY_get_raw_public_key(kp.k, kp.pub, &n) == 1 && n == 32);
    EVP_PKEY_CTX_free(c);
    return kp;
}

static void sign(const keypair *kp, const char *body, uint64_t ver, uint8_t sig[64])
{
    uint8_t msg[QCEL_SP_MAX_FILE + 32];
    size_t m = qcel_sp_message(body, strlen(body), ver, msg, sizeof msg), sl = 64;
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    CHECK(m > 0 && c && EVP_DigestSignInit(c, NULL, NULL, NULL, kp->k) == 1 && EVP_DigestSign(c, sig, &sl, msg, m) == 1 && sl == 64);
    EVP_MD_CTX_free(c);
}

static void b64enc(const uint8_t *in, size_t n, char *out)
{
    static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i, o = 0;
    for (i = 0; i < n; i += 3) {
        uint32_t w = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = a[w >> 18 & 63]; out[o++] = a[w >> 12 & 63];
        out[o++] = i + 1 < n ? a[w >> 6 & 63] : '='; out[o++] = i + 2 < n ? a[w & 63] : '=';
    }
    out[o] = '\0';
}

static void put(const char *path, const char *data, size_t n, int mode)
{
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(data, 1, n, f) == n);
    fclose(f);
    CHECK(chmod(path, (mode_t)mode) == 0);
}

static void put_key(const keypair *kp, const char *tail)
{
    char t[64];
    b64enc(kp->pub, 32, t);
    strcat(t, tail);
    put(kpath, t, strlen(t), 0644);
}

static const char *body_for(unsigned n)
{
    static char b[256];
    snprintf(b, sizeof b, "[profile.\"vision_t\".\"lab\"]\naccel.max_job_cycles = %u\n\n", 1000 + n);
    return b;
}

static size_t put_set(const keypair *kp, const char *body, uint64_t ver)
{
    static char f[QCEL_SP_MAX_FILE + 64];
    uint8_t sig[64];
    size_t n;
    sign(kp, body, ver, sig);
    n = qcel_sp_format(body, strlen(body), ver, sig, f, sizeof f);
    CHECK(n > 0);
    put(spath, f, n, 0644);
    return n;
}

static uint64_t stored(void) { uint64_t v; CHECK(qcel_ps_last_version(vpath, &v) == 0); return v; }

static int load(uint64_t *ver)
{
    qcel_modefile out;
    int rc;
    memset(&out, 0xAA, sizeof out);
    rc = qcel_ps_load(&pol, &base, qcel_ed25519_verify, &out, ver, why, sizeof why);
    if (rc == 0) live = out;
    else { unsigned char *p = (unsigned char *)&out; CHECK(p[0] == 0xAA && p[sizeof out - 1] == 0xAA); }   /* untouched on every refusal */
    return rc;
}

int main(void)
{
    static const char base_text[] =
        "[mode.lab]\naccel.clk_div = 2\naccel.queue_depth = 2\naccel.max_job_cycles = 1_000_000\n[policy]\n";
    char policy_text[1024];
    keypair a = gen(), b = gen();
    uint64_t v = 0, before;
    unsigned line = 0, it;
    int rc;

    snprintf(dir, sizeof dir, "/tmp/qcel-ps-XXXXXX");
    CHECK(mkdtemp(dir) != NULL);
    snprintf(kpath, sizeof kpath, "%s/key.pub", dir);
    snprintf(spath, sizeof spath, "%s/profiles.signed", dir);
    snprintf(vpath, sizeof vpath, "%s/profiles.version", dir);
    snprintf(policy_text, sizeof policy_text, "%sprofiles.key = \"%s\"\nprofiles.set = \"%s\"\nprofiles.state = \"%s\"\n", base_text, kpath, spath, vpath);
    CHECK(qcel_modes_load(policy_text, strlen(policy_text), &base, &line) == QCEL_MD_OK);
    pol = base.policy;
    CHECK(pol.has_profile_set);
    put_key(&a, "\n");

    /* a good set loads, its version is recorded root-only, and the profiles are the set's */
    put_set(&a, body_for(0), 1);
    CHECK(load(&v) == QCEL_PS_OK && v == 1 && live.n_profiles == 1 && live.profile[0].max_job_cycles == 1000);
    CHECK(stored() == 1);
    {   struct stat st; CHECK(stat(vpath, &st) == 0 && (st.st_mode & 0777) == 0600 && st.st_uid == geteuid()); }
    printf("# %s\n", why);

    /* a restart loads the same file again: the very set that was recorded is accepted and the store is not rewritten */
    {   struct stat s1, s2;
        CHECK(stat(vpath, &s1) == 0);
        CHECK(load(&v) == QCEL_PS_OK && v == 1 && stored() == 1 && live.profile[0].max_job_cycles == 1000);
        CHECK(stat(vpath, &s2) == 0 && s1.st_ino == s2.st_ino && s1.st_mtime == s2.st_mtime);
    }
    /* rollback: the same version with other text, and any lower version, with a perfectly good signature */
    put_set(&a, body_for(1), 1);
    CHECK(load(&v) == QCEL_PS_E_ROLLBACK && strstr(why, "rollback") && stored() == 1);
    /* a store that holds a version only (no digest) cannot vouch for the same version */
    put_set(&a, body_for(0), 1);
    CHECK(qcel_ps_store_version(vpath, 1) == 0);
    CHECK(load(&v) == QCEL_PS_E_ROLLBACK);
    CHECK(qcel_ps_store_version(vpath, 1) == 0);
    put_set(&a, body_for(2), 5);
    CHECK(load(&v) == QCEL_PS_OK && v == 5 && live.profile[0].max_job_cycles == 1002 && stored() == 5);
    put_set(&a, body_for(3), 4);
    CHECK(load(&v) == QCEL_PS_E_ROLLBACK && stored() == 5);
    put_set(&a, body_for(4), 6);
    CHECK(load(&v) == QCEL_PS_OK && stored() == 6 && live.profile[0].max_job_cycles == 1004);
    /* the daemon keeps the last good set across refusals: live is only replaced on success */
    {
        qcel_modefile good = live;
        put_set(&a, body_for(9), 2);
        CHECK(load(&v) == QCEL_PS_E_ROLLBACK && memcmp(&good, &live, sizeof good) == 0);
    }

    /* unsigned, tampered, wrong key, flipped signature, forged version */
    before = stored();
    put(spath, body_for(7), strlen(body_for(7)), 0644);
    CHECK(load(&v) == QCEL_PS_E_FORMAT && strstr(why, "unsigned") && stored() == before);
    {
        static char f[QCEL_SP_MAX_FILE + 64];
        size_t n;
        char *p;
        n = put_set(&a, body_for(8), 10);
        { FILE *fp = fopen(spath, "rb"); CHECK(fp && fread(f, 1, n, fp) == n); fclose(fp); }
        p = strstr(f, "1008"); CHECK(p != NULL);
        *p = '9';                                                  /* the body is changed after signing */
        put(spath, f, n, 0644);
        CHECK(load(&v) == QCEL_PS_E_SIG && strstr(why, "signature") && stored() == before);
        *p = '1';
        p = strstr(f, "#version 10"); CHECK(p != NULL);
        p[10] = '7';                                               /* the version is raised after signing */
        put(spath, f, n, 0644);
        CHECK(load(&v) == QCEL_PS_E_SIG && stored() == before);
        p[10] = '0';
        p = strstr(f, "#sig ") + 5;
        p[3] = p[3] == 'A' ? 'B' : 'A';                            /* one signature character */
        put(spath, f, n, 0644);
        rc = load(&v);
        CHECK((rc == QCEL_PS_E_SIG || rc == QCEL_PS_E_FORMAT) && stored() == before);
    }
    put_set(&b, body_for(8), 10);                                  /* signed by someone else */
    CHECK(load(&v) == QCEL_PS_E_SIG && stored() == before);
    put_set(&a, body_for(8), 10);
    put_key(&b, "\n");                                             /* ... or the configured key is someone else's */
    CHECK(load(&v) == QCEL_PS_E_SIG && stored() == before);
    put_key(&a, "\n");

    /* the key file */
    put(kpath, "", 0, 0644);
    CHECK(load(&v) == QCEL_PS_E_KEY);
    put(kpath, "not base64!!", 12, 0644);
    CHECK(load(&v) == QCEL_PS_E_KEY);
    put(kpath, "AAAA", 4, 0644);                                   /* decodes, but is 3 bytes */
    CHECK(load(&v) == QCEL_PS_E_KEY);
    unlink(kpath);
    CHECK(load(&v) == QCEL_PS_E_KEY && stored() == before);
    put_key(&a, "");                                               /* no trailing newline is fine too */
    CHECK(load(&v) == QCEL_PS_OK && v == 10 && stored() == 10);
    put_key(&a, "\n");

    /* the body may hold profile tables only, and only for modes the daemon has */
    put_set(&a, "[mode.evil]\naccel.clk_div = 1\naccel.queue_depth = 1\naccel.max_job_cycles = 1\n", 11);
    CHECK(load(&v) == QCEL_PS_E_BODY && stored() == 10);
    put_set(&a, "[policy]\ndwell = 0\n", 11);
    CHECK(load(&v) == QCEL_PS_E_BODY && stored() == 10);
    put_set(&a, "[profile.v_t.nosuchmode]\nadvice.variant = \"x\"\n", 11);
    CHECK(load(&v) == QCEL_PS_E_BODY && stored() == 10);
    put_set(&a, "", 11);                                           /* an empty set is valid: it clears the profiles */
    CHECK(load(&v) == QCEL_PS_OK && live.n_profiles == 0 && stored() == 11);

    /* the version store is trusted, so a damaged one stops loading rather than being guessed at */
    put_set(&a, body_for(12), 12);
    put(vpath, "garbage\n", 8, 0600);
    CHECK(load(&v) == QCEL_PS_E_STATE && strstr(why, "version store"));
    put(vpath, "011\n", 4, 0600);
    CHECK(load(&v) == QCEL_PS_E_STATE);
    put(vpath, "99999999999999999999999\n", 24, 0600);
    CHECK(load(&v) == QCEL_PS_E_STATE);
    put(vpath, "11", 2, 0600);
    CHECK(load(&v) == QCEL_PS_E_STATE);                            /* no newline */
    put(vpath, "11\n", 3, 0644);
    CHECK(load(&v) == QCEL_PS_E_STATE);                            /* readable by others: not root-only */
    put(vpath, "11\n", 3, 0600);
    CHECK(load(&v) == QCEL_PS_OK && stored() == 12);
    /* a store that cannot be written means the set is not accepted: protection never silently goes */
    put_set(&a, body_for(13), 13);
    CHECK(chmod(dir, 0500) == 0);
    if (geteuid() != 0) { CHECK(load(&v) == QCEL_PS_E_STATE && strstr(why, "cannot record")); }
    CHECK(chmod(dir, 0700) == 0);
    {   uint64_t s = stored(); CHECK(s == 12); }
    CHECK(load(&v) == QCEL_PS_OK && stored() == 13);

    /* nothing configured, nothing to check against */
    {   qcel_md_policy none; memset(&none, 0, sizeof none);
        CHECK(qcel_ps_load(&none, &base, qcel_ed25519_verify, &live, &v, why, sizeof why) == QCEL_PS_E_ARG); }
    CHECK(qcel_ps_load(&pol, &base, NULL, &live, &v, why, sizeof why) == QCEL_PS_E_ARG);

    /* random tampering: no edit of a signed file is ever accepted, and a refusal never moves the store */
    {
        static char f[QCEL_SP_MAX_FILE + 64], c[QCEL_SP_MAX_FILE + 64];
        size_t n = put_set(&a, body_for(77), 20);
        unsigned accepted = 0;
        { FILE *fp = fopen(spath, "rb"); CHECK(fp && fread(f, 1, n, fp) == n); fclose(fp); }
        for (it = 0; it < 4000; it++) {
            size_t m = n, k;
            memcpy(c, f, n);
            for (k = (size_t)(rnd() % 3) + 1; k; k--) c[rnd() % n] = (char)rnd();
            if (rnd() % 10 == 0) m = (size_t)(rnd() % (n + 1));
            if (m == n && !memcmp(c, f, n)) continue;              /* the edit changed nothing */
            put(spath, c, m, 0644);
            if (load(&v) == QCEL_PS_OK) accepted++;
            CHECK(stored() == 13);
        }
        CHECK(accepted == 0);
        put(spath, f, n, 0644);
        CHECK(load(&v) == QCEL_PS_OK && v == 20 && stored() == 20);   /* and the genuine one still loads */
    }

    unlink(kpath); unlink(spath); unlink(vpath);
    { char t[140]; snprintf(t, sizeof t, "%s.tmp", vpath); unlink(t); }
    rmdir(dir);
    EVP_PKEY_free(a.k); EVP_PKEY_free(b.k);
    printf("profset: ok (real Ed25519, throwaway keys: good, rollback, unsigned, tampered body/version/signature, wrong key, key-file faults, body limits, damaged and unwritable version store, 4000 random edits)\n");
    return 0;
}
