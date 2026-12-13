#ifndef QCEL_CASEFILE_H
#define QCEL_CASEFILE_H

#include <stddef.h>
#include <stdint.h>
#include "modes_core.h"
#include "../modes/modefile.h"

/* The safety-case export: the signed mode table and the server's admission log, rendered as one deterministic,
   reviewable plain-text "degraded modes" document. Pure C: the signature check and file reading are the caller's.

   The admission log is the server's structured log: slog2 lines (or the server's stderr mirror) that contain
   "admission seq=<n> kind=<kind> <key>=<value> ...". Everything else in the input is ignored. Values are tokens
   ([A-Za-z0-9_.-]+), decimal numbers (no sign, no leading zero) or one trailing quoted text of printable ASCII
   without a double quote. A "start" event (always sequence number 1) begins a new server session: a log that spans
   several server runs yields the last one. The input is hostile: a malformed or out-of-order admission line refuses the whole log. */

#define QCEL_CF_MAX_LOG (1u << 20)
#define QCEL_CF_MAX_LINE 512u
#define QCEL_CF_MAX_EVENTS 4096u
#define QCEL_CF_MAX_OUT (1u << 18)

enum {
    QCEL_CF_OK = 0,
    QCEL_CF_E_ARG = -1,
    QCEL_CF_E_TOOBIG = -2,      /* log over 1 MiB, or more than 4096 events, or the document over its limit */
    QCEL_CF_E_NUL = -3,
    QCEL_CF_E_SYNTAX = -4,      /* an admission line that does not follow the grammar */
    QCEL_CF_E_KIND = -5,        /* an unknown kind */
    QCEL_CF_E_ORDER = -6,       /* sequence numbers not strictly increasing */
    QCEL_CF_E_MISSING = -7,     /* no "start" event: the environment is unknown */
    QCEL_CF_E_RENDER = -8       /* the document does not fit, or a name is unusable */
};

enum { QCEL_CF_START = 1, QCEL_CF_CONTRACT, QCEL_CF_CONTRACT_DROP, QCEL_CF_ADMIT, QCEL_CF_CONFIG, QCEL_CF_SHED,
       QCEL_CF_AT_RISK, QCEL_CF_THERMAL, QCEL_CF_PROFILE_SET };

typedef struct {
    uint32_t seq;
    int kind;
    int accepted;                         /* contract, admit */
    char name[24];                        /* contract, contract_drop; admit: the contract named, "-" if none */
    char type[48], mode[32];              /* profile_set */
    char text[160];                       /* why, or the at-risk text */
    char state[8];                        /* thermal */
    uint32_t prio, mask, gen;
    uint64_t period_us, deadline_us, wcet;
    uint64_t f_hz, overhead, depth_max, job_max, clk_max;   /* start */
    uint64_t clk, depth, max, batch_ns, blocking;           /* admit, config */
    uint64_t count;                       /* shed */
} qcel_cf_event;

typedef struct {
    qcel_cf_event ev[QCEL_CF_MAX_EVENTS];
    unsigned n;
    unsigned sessions;                    /* "start" events seen; only the last session's events are kept */
} qcel_cf_log;

/* Parses the admission lines out of a log. On error *err_line is the line (1-based). */
int qcel_cf_parse_log(const char *buf, size_t len, qcel_cf_log *out, unsigned *err_line);

typedef struct {
    const qcel_modefile *modes;           /* built-in and user modes, and the policy */
    const qcel_md_profile *profiles;      /* the signed profile set */
    unsigned n_profiles;
    uint64_t profile_version;
    const qcel_cf_log *log;
} qcel_cf_in;

/* Renders the document. Returns its length (without a NUL), or a negative QCEL_CF_E_*. */
int qcel_cf_render(const qcel_cf_in *in, char *out, size_t cap);

/* Strict check of a rendered document: fixed header, sections in order, every line of a known shape, counts
   consistent with the log section, nothing after the end marker. Returns 0 or the number of the first bad line. */
unsigned qcel_cf_check(const char *doc, size_t len);

#endif
