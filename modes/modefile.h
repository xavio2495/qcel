#ifndef QCEL_MODES_MODEFILE_H
#define QCEL_MODES_MODEFILE_H

#include <stddef.h>
#include <stdint.h>

/* The mode file: operating modes for the accelerator and the scheduling around it, and per-client profiles.
   A strict TOML subset, parsed as hostile input: bounded sizes, strict numbers, no escapes, unknown keys
   refused. Four modes are built in (quiet, balanced, deadline-first, max-throughput); a user file adds
   more and may not reuse a built-in name. */

#define QCEL_MD_MAX_FILE 65536u
#define QCEL_MD_MAX_LINE 512u
#define QCEL_MD_MAX_MODES 16
#define QCEL_MD_MAX_PROFILES 32
#define QCEL_MD_MAX_SCHED 8
#define QCEL_MD_NAME_LEN 32
#define QCEL_MD_TYPE_LEN 48
#define QCEL_MD_PATH_LEN 96

#define QCEL_MD_CLK_MIN 1u
#define QCEL_MD_CLK_MAX 8u
#define QCEL_MD_QUEUE_MAX 64u
#define QCEL_MD_JOB_CYCLES_MAX (1ull << 40)
#define QCEL_MD_BATCH_MAX_NS 1000000000ull        /* a batch window never exceeds one second */
#define QCEL_MD_DURATION_MAX_NS 10000000000ull    /* sporadic budget and period: up to ten seconds */
#define QCEL_MD_DURATION_MIN_NS 1000ull           /* and at least one microsecond */

enum {
    QCEL_MD_OK = 0,
    QCEL_MD_E_ARG = -1,
    QCEL_MD_E_TOOBIG = -2,    /* file over the size limit */
    QCEL_MD_E_LINE = -3,      /* line over the length limit */
    QCEL_MD_E_NUL = -4,
    QCEL_MD_E_CHAR = -5,      /* control or non-ASCII byte */
    QCEL_MD_E_SYNTAX = -6,
    QCEL_MD_E_SECTION = -7,   /* unknown section, or a key outside one */
    QCEL_MD_E_KEY = -8,       /* unknown key, or one not allowed in this table */
    QCEL_MD_E_DUP = -9,       /* repeated section, key or sched entry; or a user mode reusing a built-in name */
    QCEL_MD_E_VALUE = -10,    /* wrong type, bad range or bad format */
    QCEL_MD_E_NUM = -11,      /* malformed number or overflow */
    QCEL_MD_E_NAME = -12,     /* bad mode, profile or process name */
    QCEL_MD_E_PATH = -13,
    QCEL_MD_E_LIMIT = -14,    /* too many modes, profiles or sched entries */
    QCEL_MD_E_MISSING = -15,  /* a required key is absent */
    QCEL_MD_E_REF = -16       /* a profile names a mode that does not exist */
};

typedef struct {
    char name[QCEL_MD_NAME_LEN];   /* process the daemon schedules */
    uint32_t uid;                  /* the owner of the processes it schedules; the daemon reads no other process (default 0) */
    uint16_t prio;                 /* 1..255 */
    uint32_t runmask;              /* 0 = leave unchanged */
    uint8_t sporadic;              /* budget, period and low are set */
    uint64_t budget, period;       /* nanoseconds */
    uint16_t low_prio;             /* below prio */
} qcel_md_sched;

typedef struct {
    char name[QCEL_MD_NAME_LEN];
    uint8_t builtin;
    uint8_t clk_div;               /* required, 1..8 */
    uint32_t queue_depth;          /* required, 1..64 */
    uint64_t max_job_cycles;       /* required, 1..2^40 */
    uint64_t batch_window;         /* nanoseconds, default 0 */
    char dma_pool[QCEL_MD_PATH_LEN];   /* empty: unchanged */
    char dvfs[QCEL_MD_NAME_LEN];       /* "", "none" or "semi-auto:low|medium|high" */
    char variant[QCEL_MD_NAME_LEN];    /* advisory model variant, may be empty */
    qcel_md_sched sched[QCEL_MD_MAX_SCHED];
    uint8_t n_sched;
} qcel_mode;

/* What a client of one secpol type gets instead of the mode's own value. Only per-client fields can be
   overridden; the clock divider, queue depth, scheduling and CPU operating point are the machine's. */
typedef struct {
    char type[QCEL_MD_TYPE_LEN];   /* secpol type */
    char mode[QCEL_MD_NAME_LEN];
    uint8_t has_max_job_cycles, has_batch_window, has_dma_pool, has_variant;
    uint64_t max_job_cycles, batch_window;
    char dma_pool[QCEL_MD_PATH_LEN];
    char variant[QCEL_MD_NAME_LEN];
} qcel_md_profile;

#define QCEL_MD_MAX_MACHINE 8
#define QCEL_MD_TICKS_MAX 1000000u

/* Which input demands which mode, and how fast modes may change. Times are in ticks, the daemon's own
   event counter, so the policy can be exercised without a clock. */
typedef struct {
    uint8_t has_thermal;
    uint32_t thermal_enter, thermal_exit;      /* milli-degrees C; enter > exit gives the hysteresis */
    char thermal_mode[QCEL_MD_NAME_LEN];
    char battery_mode[QCEL_MD_NAME_LEN];       /* demanded while on battery; empty: power does not demand */
    struct { char state[QCEL_MD_NAME_LEN]; char mode[QCEL_MD_NAME_LEN]; } machine[QCEL_MD_MAX_MACHINE];
    uint8_t n_machine;
    char default_mode[QCEL_MD_NAME_LEN];       /* before any request; empty: balanced */
    uint8_t has_dwell, has_rate;
    uint32_t dwell;                            /* minimum ticks a mode stays before a non-forced change */
    uint32_t rate_max, rate_window;            /* at most rate_max switches per rate_window ticks */
    uint8_t has_operator_uid;
    uint32_t operator_uid;                     /* only this uid may write /dev/qcel/mode */
    /* Where profiles come from: a set signed with the integrator's Ed25519 key. All three or none. */
    uint8_t has_profile_set;
    char profiles_key[QCEL_MD_PATH_LEN];       /* the raw 32-byte public key, base64 */
    char profiles_set[QCEL_MD_PATH_LEN];       /* the signed profile-set file */
    char profiles_state[QCEL_MD_PATH_LEN];     /* the last accepted version; root-only; written by the daemon */
} qcel_md_policy;

typedef struct {
    qcel_mode mode[QCEL_MD_MAX_MODES];
    unsigned n_modes;
    qcel_md_profile profile[QCEL_MD_MAX_PROFILES];
    unsigned n_profiles;
    qcel_md_policy policy;
    uint8_t has_policy;
} qcel_modefile;

/* Parses one text on its own. On error *out is zeroed and *err_line (if non-NULL) is the offending line
   (0 when not tied to a line). Nothing is built in here. */
int qcel_modes_parse(const char *buf, size_t len, qcel_modefile *out, unsigned *err_line);

/* The four built-in modes. */
int qcel_modes_defaults(qcel_modefile *out);

/* The built-in modes plus a user file. User modes may not reuse a built-in name; profiles may name any
   mode. On error *out is zeroed. */
int qcel_modes_load(const char *user, size_t len, qcel_modefile *out, unsigned *err_line);

/* The profile tables of a signed set, against the modes of `base`. The text may hold ONLY [profile."type"."mode"] tables
   (a [mode] or [policy] section is refused), and every profile must name a mode of base. *out is base with its profiles
   replaced by the set's; on error it is zeroed and base is untouched. */
int qcel_modes_load_profiles(const qcel_modefile *base, const char *text, size_t len, qcel_modefile *out, unsigned *err_line);

const qcel_mode *qcel_modes_find(const qcel_modefile *m, const char *name);
/* The name rules the parser applies: a mode name, and a lower-case token (machine states, variants). */
int qcel_modes_name_ok(const char *s);
int qcel_modes_token_ok(const char *s);

/* Canonical text for the user part (non-built-in modes and all profiles) that qcel_modes_parse accepts and
   that parses back to the same values. Returns the length written (without the NUL) or -1 if cap is too small. */
int qcel_modes_render(const qcel_modefile *m, char *buf, size_t cap);

/* The built-in modes as text, for documentation and tests. */
extern const char qcel_modes_builtin_text[];

#endif
