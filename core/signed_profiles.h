#ifndef QCEL_CORE_SIGNED_PROFILES_H
#define QCEL_CORE_SIGNED_PROFILES_H

#include <stddef.h>
#include <stdint.h>

/* The signed profile-set file: what the tuner proposes and the integrator approves, and what the daemon accepts.
   Plain text, at most QCEL_SP_MAX_FILE bytes:

     <body>                      the profile tables, canonical text (qcel_modes_render of a file holding only profiles)
     #qcel-sig v1
     #version <decimal, > 0, no leading zero>
     #sig <base64 of the 64-byte Ed25519 signature, 88 characters>

   Each trailer line ends in a newline and nothing follows the last one. The signature covers
     "qcel-profiles-v1\n" + the version as 8 bytes big-endian + the body (up to, not including, the "#qcel-sig v1" line).
   Pure C with no crypto: signing and verifying are done by the caller with OpenSSL. The file is hostile input. */

#define QCEL_SP_MAX_FILE 16384u
#define QCEL_SP_SIG_LEN 64
#define QCEL_SP_PREFIX "qcel-profiles-v1\n"

enum {
    QCEL_SP_OK = 0,
    QCEL_SP_E_ARG = -1,
    QCEL_SP_E_TOOBIG = -2,    /* over QCEL_SP_MAX_FILE */
    QCEL_SP_E_NUL = -3,       /* a NUL byte or other control character where only text is allowed */
    QCEL_SP_E_TRAILER = -4,   /* the three trailer lines are missing, mis-ordered, or something follows them */
    QCEL_SP_E_VERSION = -5,   /* not digits, a leading zero, zero, or larger than 64 bits */
    QCEL_SP_E_SIG = -6,       /* the signature is not 88 canonical base64 characters */
    QCEL_SP_E_B64 = -7        /* qcel_sp_b64: bad character, length or padding */
};

/* Splits a file into its body (a pointer into buf), version and signature. */
int qcel_sp_parse(const char *buf, size_t len, const char **body, size_t *body_len, uint64_t *version, uint8_t sig[QCEL_SP_SIG_LEN]);

/* The bytes that are signed. Returns their count, or 0 if cap is too small. */
size_t qcel_sp_message(const char *body, size_t body_len, uint64_t version, uint8_t *out, size_t cap);

/* Strict base64 (standard alphabet, canonical padding, no whitespace). On success *got is the byte count. */
int qcel_sp_b64(const char *s, size_t n, uint8_t *out, size_t cap, size_t *got);
/* A version: decimal digits, no leading zero (so above zero), within 64 bits. */
int qcel_sp_parse_version(const char *s, size_t n, uint64_t *v);

/* body + trailer, as a file. The body must be empty or end in a newline and contain no NUL. Returns the length, or 0 if it
   does not fit or the arguments are not valid. */
size_t qcel_sp_format(const char *body, size_t body_len, uint64_t version, const uint8_t sig[QCEL_SP_SIG_LEN], char *out, size_t cap);

#endif
