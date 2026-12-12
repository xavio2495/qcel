/*
 * qcel-casefile: the safety-case export. From a SIGNED profile set (verified here with the integrator's public key,
 * refused if it does not verify), the mode file, and the server's admission log, writes one deterministic plain-text
 * "degraded modes" document: each mode with its knobs and its admission result against the contracts the log shows,
 * the contracts, the signed client profiles, the forced-switch policy, and every admission event and refusal seen.
 *
 *   qcel-casefile --modes <mode-file> --signed <signed-set> --pubkey <public.b64> --log <log-file> [--out <file>]
 *   qcel-casefile --check <document>      strictly parses a document this tool produced; exit 0 if it is well formed
 *
 * The log is whatever slog2info printed (or the server's stderr): lines with "admission seq=..." are used, the rest
 * ignored; a malformed admission line refuses the whole log. No timestamps are copied: the document is the same for the
 * same inputs. Counts only; no timings.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <openssl/evp.h>
#include "../core/casefile.h"
#include "../core/signed_profiles.h"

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

static int verify(const uint8_t pub[32], const uint8_t *msg, size_t n, const uint8_t sig[64])
{
    EVP_PKEY *k = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pub, 32);
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    int ok = k && c && EVP_DigestVerifyInit(c, NULL, NULL, NULL, k) == 1 && EVP_DigestVerify(c, sig, 64, msg, n) == 1;
    EVP_MD_CTX_free(c);
    EVP_PKEY_free(k);
    return ok;
}

static int same_profile(const qcel_md_profile *a, const qcel_md_profile *b) { return !strcmp(a->type, b->type) && !strcmp(a->mode, b->mode); }

int main(int argc, char **argv)
{
    static char modes_txt[QCEL_MD_MAX_FILE + 1], signed_txt[QCEL_SP_MAX_FILE + 1], joined[QCEL_MD_MAX_FILE + QCEL_SP_MAX_FILE + 2];
    static char doc[QCEL_CF_MAX_OUT + 1];
    const char *modes_path = NULL, *signed_path = NULL, *pub_path = NULL, *log_path = NULL, *out_path = NULL, *check_path = NULL;
    int a;

    for (a = 1; a < argc; a += 2) { /* every option takes one value */
        const char *o = argv[a], *v = a + 1 < argc ? argv[a + 1] : NULL;
        if (!v) goto usage;
        if (!strcmp(o, "--modes")) modes_path = v;
        else if (!strcmp(o, "--signed")) signed_path = v;
        else if (!strcmp(o, "--pubkey")) pub_path = v;
        else if (!strcmp(o, "--log")) log_path = v;
        else if (!strcmp(o, "--out")) out_path = v;
        else if (!strcmp(o, "--check")) check_path = v;
        else goto usage;
    }
    if (check_path) {
        long n = slurp(check_path, doc, QCEL_CF_MAX_OUT);
        unsigned bad;
        if (n < 0) { fprintf(stderr, "qcel-casefile: cannot read %s\n", check_path); return 1; }
        bad = qcel_cf_check(doc, (size_t)n);
        if (bad) { fprintf(stderr, "qcel-casefile: %s is not a well-formed case file (line %u)\n", check_path, bad); return 1; }
        printf("well formed\n");
        return 0;
    }
    if (!modes_path || !signed_path || !pub_path || !log_path) goto usage;

    {
        char keytext[64];
        uint8_t pub[32], sig[QCEL_SP_SIG_LEN];
        static uint8_t msg[QCEL_SP_MAX_FILE + 64];
        long mlen = slurp(modes_path, modes_txt, QCEL_MD_MAX_FILE), slen = slurp(signed_path, signed_txt, QCEL_SP_MAX_FILE),
             klen = slurp(pub_path, keytext, sizeof keytext - 1);
        const char *body;
        size_t blen, got = 0, msglen;
        uint64_t version;
        static qcel_modefile mfa, mfb;
        static qcel_cf_log log;
        qcel_md_profile *signed_profiles;
        unsigned n_signed = 0, i, j, err = 0;
        char *logbuf;
        long loglen;
        int rc;
        qcel_cf_in in;
        FILE *out;

        if (mlen < 0 || slen < 0 || klen < 44 || klen > 45) { fprintf(stderr, "qcel-casefile: cannot read an input (or one is too big)\n"); return 1; }
        if (klen == 45) { if (keytext[44] != '\n') return 1; klen = 44; }
        if (qcel_sp_b64(keytext, (size_t)klen, pub, sizeof pub, &got) != QCEL_SP_OK || got != 32) { fprintf(stderr, "qcel-casefile: bad public key\n"); return 1; }
        /* refuse unverified input: nothing below runs unless the signature holds */
        if (qcel_sp_parse(signed_txt, (size_t)slen, &body, &blen, &version, sig) != QCEL_SP_OK) { fprintf(stderr, "qcel-casefile: the signed set is malformed: refused\n"); return 1; }
        msglen = qcel_sp_message(body, blen, version, msg, sizeof msg);
        if (!msglen || !verify(pub, msg, msglen, sig)) { fprintf(stderr, "qcel-casefile: the signature does not verify: refused\n"); return 1; }

        rc = qcel_modes_load(modes_txt, (size_t)mlen, &mfa, &err);
        if (rc != QCEL_MD_OK) { fprintf(stderr, "qcel-casefile: the mode file does not parse (line %u)\n", err); return 1; }
        if ((size_t)mlen + 1 + blen > sizeof joined) return 1;
        memcpy(joined, modes_txt, (size_t)mlen); joined[mlen] = '\n'; memcpy(joined + mlen + 1, body, blen);
        rc = qcel_modes_load(joined, (size_t)mlen + 1 + blen, &mfb, &err);
        if (rc != QCEL_MD_OK) { fprintf(stderr, "qcel-casefile: the signed profiles do not fit the mode file (error %d)\n", rc); return 1; }
        signed_profiles = calloc(QCEL_MD_MAX_PROFILES, sizeof *signed_profiles);
        if (!signed_profiles) return 1;
        for (i = 0; i < mfb.n_profiles; i++) {
            int dup = 0;
            for (j = 0; j < mfa.n_profiles; j++) if (same_profile(&mfa.profile[j], &mfb.profile[i])) dup = 1;
            if (!dup) signed_profiles[n_signed++] = mfb.profile[i];
        }

        logbuf = malloc(QCEL_CF_MAX_LOG + 1);
        if (!logbuf) return 1;
        loglen = slurp(log_path, logbuf, QCEL_CF_MAX_LOG);
        if (loglen < 0) { fprintf(stderr, "qcel-casefile: cannot read %s (or it is too big)\n", log_path); return 1; }
        rc = qcel_cf_parse_log(logbuf, (size_t)loglen, &log, &err);
        if (rc) { fprintf(stderr, "qcel-casefile: the admission log is refused (error %d at line %u)\n", rc, err); return 1; }

        in.modes = &mfa; in.profiles = signed_profiles; in.n_profiles = n_signed; in.profile_version = version; in.log = &log;
        rc = qcel_cf_render(&in, doc, QCEL_CF_MAX_OUT);
        if (rc < 0) { fprintf(stderr, "qcel-casefile: cannot render the document (error %d)\n", rc); return 1; }
        if (qcel_cf_check(doc, (size_t)rc)) { fprintf(stderr, "qcel-casefile: internal error: the document does not check\n"); return 1; }
        out = out_path ? fopen(out_path, "wb") : stdout;
        if (!out) { fprintf(stderr, "qcel-casefile: cannot write %s\n", out_path); return 1; }
        fwrite(doc, 1, (size_t)rc, out);
        if (out_path) fclose(out);
        free(logbuf); free(signed_profiles);
    }
    return 0;
usage:
    fprintf(stderr, "usage: qcel-casefile --modes F --signed F --pubkey F --log F [--out F] | --check F\n");
    return 2;
}
