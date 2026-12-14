/* Makes the signed profile sets the on-target daemon test uses, with a throwaway Ed25519 key generated now: the private
   key lives in memory only and is never written. Usage: mksigned DIR. Writes into DIR:
     sp_key.pub     the public key, base64        sp_good1/2/3   versions 1, 2, 3 (400000, 450000, 500000 cycles)
     sp_good3b      version 3 again with other text (510000 cycles)
     sp_tampered    version 4, body changed after signing        sp_wrongkey   version 9, signed by another key
     sp_unsigned    the body alone */
#define _POSIX_C_SOURCE 200809L
#include "../../core/signed_profiles.h"
#include "../../modes/modefile.h"
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void die(const char *m) { fprintf(stderr, "mksigned: %s\n", m); exit(1); }

static EVP_PKEY *keygen(uint8_t pub[32])
{
    EVP_PKEY *k = NULL;
    EVP_PKEY_CTX *c = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
    size_t n = 32;
    if (!c || EVP_PKEY_keygen_init(c) != 1 || EVP_PKEY_keygen(c, &k) != 1 || EVP_PKEY_get_raw_public_key(k, pub, &n) != 1) die("key generation failed");
    EVP_PKEY_CTX_free(c);
    return k;
}

static void b64(const uint8_t *in, size_t n, char *out)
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

static void write_file(const char *dir, const char *name, const char *data, size_t n)
{
    char path[256];
    FILE *f;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    f = fopen(path, "wb");
    if (!f || fwrite(data, 1, n, f) != n) die("cannot write a file");
    fclose(f);
}

static size_t body_text(unsigned cycles, char *out, size_t cap)
{
    qcel_modefile m;
    int n;
    memset(&m, 0, sizeof m);
    m.n_profiles = 1;
    strcpy(m.profile[0].type, "vision_t");
    strcpy(m.profile[0].mode, "lab");
    m.profile[0].has_max_job_cycles = 1;
    m.profile[0].max_job_cycles = cycles;
    n = qcel_modes_render(&m, out, cap);
    if (n <= 0) die("render failed");
    return (size_t)n;
}

static void signed_set(const char *dir, const char *name, EVP_PKEY *k, const char *body, size_t bl, uint64_t ver, int tamper)
{
    uint8_t msg[QCEL_SP_MAX_FILE + 32], sig[64];
    char file[QCEL_SP_MAX_FILE + 64];
    size_t ml = qcel_sp_message(body, bl, ver, msg, sizeof msg), sl = 64, fl;
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    if (!ml || !c || EVP_DigestSignInit(c, NULL, NULL, NULL, k) != 1 || EVP_DigestSign(c, sig, &sl, msg, ml) != 1) die("signing failed");
    EVP_MD_CTX_free(c);
    if (tamper) {                                                  /* the file carries a different body than the one signed */
        char t[1024];
        memcpy(t, body, bl);
        t[bl - 3] = t[bl - 3] == '9' ? '8' : '9';
        fl = qcel_sp_format(t, bl, ver, sig, file, sizeof file);
    } else {
        fl = qcel_sp_format(body, bl, ver, sig, file, sizeof file);
    }
    if (!fl) die("format failed");
    write_file(dir, name, file, fl);
}

int main(int argc, char **argv)
{
    uint8_t pub[32], pub2[32];
    char key64[64], body[1024];
    EVP_PKEY *a, *b;
    size_t bl;

    if (argc != 2) die("usage: mksigned DIR");
    a = keygen(pub);
    b = keygen(pub2);
    b64(pub, 32, key64);
    strcat(key64, "\n");
    write_file(argv[1], "sp_key.pub", key64, strlen(key64));
    bl = body_text(400000, body, sizeof body); signed_set(argv[1], "sp_good1", a, body, bl, 1, 0);
    bl = body_text(450000, body, sizeof body); signed_set(argv[1], "sp_good2", a, body, bl, 2, 0);
    bl = body_text(500000, body, sizeof body); signed_set(argv[1], "sp_good3", a, body, bl, 3, 0);
    bl = body_text(510000, body, sizeof body); signed_set(argv[1], "sp_good3b", a, body, bl, 3, 0);
    bl = body_text(777777, body, sizeof body); signed_set(argv[1], "sp_tampered", a, body, bl, 4, 1);
    bl = body_text(123456, body, sizeof body); signed_set(argv[1], "sp_wrongkey", b, body, bl, 9, 0);
    bl = body_text(222222, body, sizeof body); write_file(argv[1], "sp_unsigned", body, bl);
    EVP_PKEY_free(a);
    EVP_PKEY_free(b);
    return 0;
}
