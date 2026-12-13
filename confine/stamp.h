#ifndef QCEL_CONFINE_STAMP_H
#define QCEL_CONFINE_STAMP_H

#include <stddef.h>
#include "plan.h"

/* The facts stamp: what a generated security policy was generated FROM.
 *
 * A policy names interrupt numbers, BAR addresses and the like as literals, and MSI vectors are numbered as they are handed out,
 * so in a later boot a number the policy grants can belong to another device (and the device's own can be missing from the policy).
 * Narrowing at spawn does not help: for a process with a policy type the type's grant is what counts (measured in the secure suite).
 * So the launcher checks instead: `qcel-confine --secpol` writes this stamp next to the policy it generates, the manifest names the
 * stamp ([security] stamp = "/path"), and at launch the launcher renders the stamp for the LIVE device facts and refuses to start the
 * driver unless it is byte for byte the stored one. With live == stamp the grant is exactly the device's own, by construction.
 *
 * The stamp is the plan itself in canonical text (the device selector, path, security type, and every ability grant with its exact
 * range), then the SHA-256 of all of that. The digest catches a truncated, damaged or partly edited file; it is not a secret, and
 * someone who can rewrite both the stamp and the policy defeats it, so both must live where only the installer can write.
 *
 * RESIDUAL, stated plainly: this guards drivers that are started through qcel-confine. A driver started some other way, under the
 * same policy type, is not covered. The stored stamp is hostile input to the parser (bounded, strict) like every other file here.
 */
#define QCEL_STAMP_MAX 4096u
#define QCEL_STAMP_REFUSED 125   /* the launcher's exit status for a refusal, the same as any other launch refusal */

enum {
    QCEL_STAMP_OK = 0,
    QCEL_STAMP_E_ARG = -1,
    QCEL_STAMP_E_FULL = -2,      /* the buffer is too small for the rendering */
    QCEL_STAMP_E_TOOBIG = -3,    /* the stored stamp is over the size limit */
    QCEL_STAMP_E_FORMAT = -4,    /* not a stamp: wrong header, a bad line, a control or non-ASCII byte, text after the digest */
    QCEL_STAMP_E_DIGEST = -5,    /* the digest does not match the text above it */
    QCEL_STAMP_E_MISMATCH = -6   /* a well-formed stamp for different facts */
};

/* Renders the stamp for a manifest and its plan, NUL-terminated, deterministic. Returns the length, or a negative code. */
int qcel_stamp_render(const qcel_manifest *m, const qcel_plan *p, char *buf, size_t cap);

/* Checks a stored stamp (n bytes, hostile) against the facts-derived rendering `live`: bounded size, strict format, digest, then
   equality. Returns QCEL_STAMP_OK only when every byte is the same. */
int qcel_stamp_check(const char *stored, size_t n, const char *live);

const char *qcel_stamp_why(int code);

#endif
