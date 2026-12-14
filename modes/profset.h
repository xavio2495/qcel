#ifndef QCEL_MODES_PROFSET_H
#define QCEL_MODES_PROFSET_H

#include <stddef.h>
#include <stdint.h>
#include "modefile.h"

/* Loading a signed profile set. The daemon accepts profiles from no other place: the file must carry a valid Ed25519
   signature by the integrator's key (core/signed_profiles.h), must have a version greater than the last one accepted (or the very set that was accepted, so a restart reloads it),
   and may hold nothing but [profile] tables. Anything else is refused with a reason that names which of these failed,
   and the caller keeps running the set it already had. The files are hostile input. */

enum {
    QCEL_PS_OK = 0,
    QCEL_PS_E_ARG,
    QCEL_PS_E_KEY,        /* the public key file is missing or is not a 32-byte base64 key */
    QCEL_PS_E_READ,       /* the set file cannot be read */
    QCEL_PS_E_FORMAT,     /* not a signed set: no trailer (unsigned), or a malformed one */
    QCEL_PS_E_SIG,        /* the signature does not verify: tampered, or signed with another key */
    QCEL_PS_E_ROLLBACK,   /* its version is not greater than the last accepted one */
    QCEL_PS_E_BODY,       /* the signed text is not a valid profile-only set for these modes */
    QCEL_PS_E_STATE       /* the version store is unreadable, corrupt, not root-only, or cannot be written */
};

/* 0 when sig is a valid Ed25519 signature of msg under pub; any other value otherwise. */
typedef int (*qcel_verify_fn)(const uint8_t pub[32], const uint8_t *msg, size_t n, const uint8_t sig[64]);

/* The last accepted version from a store file; 0 when the file does not exist. The file must be owned by the caller,
   mode 0600, plain decimal. Returns 0 or QCEL_PS_E_STATE. */
int qcel_ps_last_version(const char *path, uint64_t *version);
/* The same, and the signature of the set that was recorded (its digest); *has_digest is 0 for a store that holds a version only. */
int qcel_ps_last_state(const char *path, uint64_t *version, uint8_t digest[64], int *has_digest);
/* Writes the version: to a temporary file next to it, synced, then renamed over it, mode 0600. */
int qcel_ps_store_version(const char *path, uint64_t version);

/* Verifies and loads. On success *out is base with its profiles replaced by the set's and *version is the set's version
   (already stored). On any error *out is untouched, the store is unchanged, and why holds the reason (one line). */
int qcel_ps_load(const qcel_md_policy *pol, const qcel_modefile *base, qcel_verify_fn verify, qcel_modefile *out, uint64_t *version,
                 char *why, size_t cap);

/* Ed25519 verification through OpenSSL (modes/crypto/verify.c): the verify function the daemon passes in. */
int qcel_ed25519_verify(const uint8_t pub[32], const uint8_t *msg, size_t n, const uint8_t sig[64]);

#endif
