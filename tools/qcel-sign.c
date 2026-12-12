/*
 * qcel-sign: the integrator signs an approved profile set with their own Ed25519 private key.
 *
 *   qcel-sign genkey <private.pem>              make a key pair (refuses to overwrite; file mode 0600)
 *   qcel-sign pub <private.pem>                 print the raw 32-byte public key as base64: the file the daemon is given
 *   qcel-sign sign <private.pem> <version> <body-file>    write the signed set to stdout
 *   qcel-sign verify <public.b64> <signed-file>           exit 0 only if the file is well formed and its signature holds
 *
 * The signed file is the canonical profile text, then a three-line trailer carrying the version (which must only
 * ever grow) and the signature over "qcel-profiles-v1\n" + the version as 8 bytes big-endian + the body.
 * The private key is never written anywhere but the file named to genkey, and never printed.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include "../core/signed_profiles.h"
#include "../modes/modefile.h"

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64enc(const uint8_t *in, size_t n, char *out)
{
    size_t i, o = 0;
    for (i = 0; i + 2 < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8 | in[i + 2];
        out[o++] = B64[v >> 18]; out[o++] = B64[v >> 12 & 63]; out[o++] = B64[v >> 6 & 63]; out[o++] = B64[v & 63];
    }
    if (n - i == 1) { uint32_t v = (uint32_t)in[i] << 16; out[o++] = B64[v >> 18]; out[o++] = B64[v >> 12 & 63]; out[o++] = '='; out[o++] = '='; }
    else if (n - i == 2) { uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8; out[o++] = B64[v >> 18]; out[o++] = B64[v >> 12 & 63]; out[o++] = B64[v >> 6 & 63]; out[o++] = '='; }
    out[o] = '\0';
}

/* Reads a whole file of at most cap bytes; -1 on any problem (too big included). */
static long slurp(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f) return -1;
    n = fread(buf, 1, cap, f);
    if (ferror(f) || (n == cap && fgetc(f) != EOF)) { fclose(f); return -1; }
    fclose(f);
    return (long)n;
}

static EVP_PKEY *load_private(const char *path)
{
    FILE *f = fopen(path, "rb");
    EVP_PKEY *k;
    if (!f) return NULL;
    k = PEM_read_PrivateKey(f, NULL, NULL, NULL);
    fclose(f);
    if (k && EVP_PKEY_id(k) != EVP_PKEY_ED25519) { EVP_PKEY_free(k); return NULL; }
    return k;
}

static int pub_raw(EVP_PKEY *k, uint8_t out[32])
{
    size_t n = 32;
    return EVP_PKEY_get_raw_public_key(k, out, &n) == 1 && n == 32;
}

/* A version as written in the trailer: decimal digits, no leading zero, non-zero, fits 64 bits. */
static int parse_version(const char *s, uint64_t *v)
{
    uint64_t acc = 0;
    size_t i;
    if (!s || !s[0] || s[0] == '0' || strlen(s) > 20) return -1;
    for (i = 0; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        if (acc > (UINT64_MAX - (uint64_t)(s[i] - '0')) / 10) return -1;
        acc = acc * 10 + (uint64_t)(s[i] - '0');
    }
    *v = acc;
    return acc ? 0 : -1;
}

static int sign_msg(EVP_PKEY *k, const uint8_t *msg, size_t n, uint8_t sig[64])
{
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    size_t sl = 64;
    int ok = c && EVP_DigestSignInit(c, NULL, NULL, NULL, k) == 1 && EVP_DigestSign(c, sig, &sl, msg, n) == 1 && sl == 64;
    EVP_MD_CTX_free(c);
    return ok;
}

static int verify_msg(const uint8_t pub[32], const uint8_t *msg, size_t n, const uint8_t sig[64])
{
    EVP_PKEY *k = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pub, 32);
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    int ok = k && c && EVP_DigestVerifyInit(c, NULL, NULL, NULL, k) == 1 && EVP_DigestVerify(c, sig, 64, msg, n) == 1;
    EVP_MD_CTX_free(c);
    EVP_PKEY_free(k);
    return ok;
}

int main(int argc, char **argv)
{
    static char buf[QCEL_SP_MAX_FILE + 1], out[QCEL_SP_MAX_FILE + 1];
    static uint8_t msg[QCEL_SP_MAX_FILE + 64];

    if (argc == 3 && !strcmp(argv[1], "genkey")) {
        EVP_PKEY_CTX *c = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
        EVP_PKEY *k = NULL;
        int fd = open(argv[2], O_WRONLY | O_CREAT | O_EXCL, 0600);
        FILE *f;
        if (fd < 0) { fprintf(stderr, "qcel-sign: cannot create %s (it must not exist)\n", argv[2]); return 1; }
        if (!c || EVP_PKEY_keygen_init(c) != 1 || EVP_PKEY_keygen(c, &k) != 1 || !(f = fdopen(fd, "w"))) { fprintf(stderr, "qcel-sign: key generation failed\n"); return 1; }
        if (PEM_write_PrivateKey(f, k, NULL, NULL, 0, NULL, NULL) != 1) { fprintf(stderr, "qcel-sign: cannot write the key\n"); return 1; }
        fclose(f);
        EVP_PKEY_free(k); EVP_PKEY_CTX_free(c);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "pub")) {
        EVP_PKEY *k = load_private(argv[2]);
        uint8_t raw[32];
        char text[64];
        if (!k || !pub_raw(k, raw)) { fprintf(stderr, "qcel-sign: not an Ed25519 private key: %s\n", argv[2]); return 1; }
        b64enc(raw, 32, text);
        printf("%s\n", text);
        EVP_PKEY_free(k);
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "sign")) {
        EVP_PKEY *k = load_private(argv[2]);
        uint64_t version;
        long len;
        uint8_t sig[64];
        char sigtext[96];
        size_t mlen, flen;
        qcel_modefile *mf;
        unsigned line = 0;
        int rc;
        if (!k) { fprintf(stderr, "qcel-sign: cannot read an Ed25519 private key from %s\n", argv[2]); return 1; }
        if (parse_version(argv[3], &version)) { fprintf(stderr, "qcel-sign: the version must be decimal digits, without a leading zero, and above zero\n"); return 1; }
        len = slurp(argv[4], buf, QCEL_SP_MAX_FILE - 256);
        if (len < 0) { fprintf(stderr, "qcel-sign: cannot read %s (or it is too big)\n", argv[4]); return 1; }
        /* the body must be what the daemon will accept: profile tables only */
        mf = calloc(1, sizeof *mf);
        {   /* profile tables only: every section header is [profile.<type>.<mode>]; the mode itself lives in the daemon's own file */
            const char *p = buf, *end = buf + len;
            int only_profiles = 1;
            while (p < end) {
                if (*p == '[' && (size_t)(end - p) >= 9 && strncmp(p, "[profile.", 9) != 0) only_profiles = 0;
                while (p < end && *p != '\n') p++;
                if (p < end) p++;
            }
            rc = mf ? qcel_modes_parse(buf, (size_t)len, mf, &line) : QCEL_MD_E_ARG;
            if (!only_profiles || (rc != QCEL_MD_OK && rc != QCEL_MD_E_REF) || (rc == QCEL_MD_OK && (mf->n_modes != 0 || mf->has_policy))) rc = -99;
            else rc = 0;
        }
        if (rc) {
            fprintf(stderr, "qcel-sign: %s is not a profile set (profile tables only; error near line %u)\n", argv[4], line);
            return 1;
        }
        free(mf);
        mlen = qcel_sp_message(buf, (size_t)len, version, msg, sizeof msg);
        if (!mlen || !sign_msg(k, msg, mlen, sig)) { fprintf(stderr, "qcel-sign: signing failed\n"); return 1; }
        b64enc(sig, 64, sigtext);
        flen = qcel_sp_format(buf, (size_t)len, version, sig, out, sizeof out);
        if (!flen) { fprintf(stderr, "qcel-sign: the body must end in a newline and fit the size limit\n"); return 1; }
        fwrite(out, 1, flen, stdout);
        EVP_PKEY_free(k);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "verify")) {
        char keytext[64];
        uint8_t pub[32], sig[64];
        long klen = slurp(argv[2], keytext, sizeof keytext - 1), len;
        size_t got = 0, mlen, blen;
        const char *body;
        uint64_t version;
        if (klen < 44 || klen > 45) { fprintf(stderr, "qcel-sign: not a public key file\n"); return 1; }
        if (klen == 45) { if (keytext[44] != '\n') return 1; klen = 44; }
        if (qcel_sp_b64(keytext, (size_t)klen, pub, sizeof pub, &got) != QCEL_SP_OK || got != 32) { fprintf(stderr, "qcel-sign: the public key is not 32 bytes of base64\n"); return 1; }
        len = slurp(argv[3], buf, QCEL_SP_MAX_FILE);
        if (len < 0) { fprintf(stderr, "qcel-sign: cannot read %s (or it is too big)\n", argv[3]); return 1; }
        if (qcel_sp_parse(buf, (size_t)len, &body, &blen, &version, sig) != QCEL_SP_OK) { fprintf(stderr, "qcel-sign: malformed signed file\n"); return 1; }
        mlen = qcel_sp_message(body, blen, version, msg, sizeof msg);
        if (!mlen || !verify_msg(pub, msg, mlen, sig)) { fprintf(stderr, "qcel-sign: the signature does not hold\n"); return 1; }
        printf("version %llu\n", (unsigned long long)version);
        return 0;
    }
    fprintf(stderr, "usage: qcel-sign genkey <private.pem> | pub <private.pem> | sign <private.pem> <version> <body-file> | verify <public.b64> <signed-file>\n");
    return 2;
}
