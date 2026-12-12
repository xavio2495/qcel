#ifndef QCEL_MODES_CTL_H
#define QCEL_MODES_CTL_H

#include <stddef.h>
#include <stdint.h>
#include "modefile.h"

/* The decision logic of the qcel-modes daemon, with no QNX headers and no clock. Inputs arrive as calls
   carrying a tick (the daemon's own event counter); effects leave through an ops table. Every input is
   treated as hostile: names are validated, ticks never run backwards, bounded history.

   Precedence when several inputs want different modes: thermal > power > machine > operator. A mode
   demanded by thermal or power is FORCED: it cannot be refused, and if it breaks a contract the daemon
   sheds best-effort work and raises DEADLINE_AT_RISK instead of staying silent. Everything else must pass
   the admission check and respects the dwell time and the rate limit. */

enum { QCEL_SRC_OPERATOR = 0, QCEL_SRC_MACHINE = 1, QCEL_SRC_POWER = 2, QCEL_SRC_THERMAL = 3, QCEL_SRC_N = 4 };
const char *qcel_src_name(int src);

/* The knobs the server enforces. batch_window is in nanoseconds. */
typedef struct { uint32_t clk_div, queue_depth; uint64_t max_job_cycles, batch_window; } qcel_ctl_cfg;
void qcel_cfg_of(qcel_ctl_cfg *out, const qcel_mode *m);

/* One step of a transition changes exactly one knob. Returns the number of steps (0 when nothing differs).
   Order (agreed with the server's own planner): what relieves first (shrink max_job_cycles, speed the clock, shrink
   queue depth, shrink batch window), then what costs capacity (slow the clock, grow max_job_cycles, grow queue depth,
   grow batch window). At most QCEL_CTL_MAX_STEPS. */
#define QCEL_CTL_MAX_STEPS 4
unsigned qcel_cfg_plan(const qcel_ctl_cfg *from, const qcel_ctl_cfg *to, qcel_ctl_cfg steps[QCEL_CTL_MAX_STEPS]);

#define QCEL_CTL_WHY 160
#define QCEL_CTL_HIST 64              /* switches remembered for the rate limit */
enum { QCEL_LOG_INFO = 0, QCEL_LOG_WARN = 1, QCEL_LOG_ERROR = 2 };

typedef struct {
    void *ctx;
    /* 0 when the configuration keeps every contract; otherwise fills why (text naming the contract) */
    int (*admit)(void *ctx, const qcel_ctl_cfg *cfg, char *why, size_t cap);
    /* applies one step at a job boundary; 0 or an errno value */
    int (*apply)(void *ctx, const qcel_ctl_cfg *cfg);
    /* cancels queued best-effort jobs; *n = how many */
    int (*shed)(void *ctx, unsigned *n);
    void (*at_risk)(void *ctx, const char *why);
    void (*log)(void *ctx, int level, const char *msg);
} qcel_ctl_ops;

typedef struct {
    const qcel_modefile *mf;          /* not owned; must outlive the controller */
    qcel_ctl_ops ops;
    unsigned cur;                     /* index of the mode in force */
    int reason;                       /* source that put it there */
    uint64_t seq;                     /* switches so far: "since" */
    uint64_t tick, last_switch;
    uint64_t hist[QCEL_CTL_HIST];     /* ticks of recent switches, newest at hist[(nhist - 1) % HIST] */
    unsigned nhist;
    int dem_set[QCEL_SRC_N];
    unsigned dem_mode[QCEL_SRC_N];
    uint8_t hot, battery;
    char refused[QCEL_CTL_WHY + QCEL_MD_NAME_LEN + 4];   /* last refused request and why; empty if none */
    uint64_t n_switch, n_refused, n_forced, n_shed, n_risk, n_ignored;
    qcel_ctl_cfg cfg;                     /* configuration in force */
    uint8_t blocked;                      /* the wanted mode was refused and no input has changed since: not retried */
    uint8_t deferred_logged;
} qcel_ctl;

/* Starts in the policy's default mode (or "balanced", or the first mode), applied without a check:
   there is nothing to stay compatible with yet. */
int qcel_ctl_init(qcel_ctl *c, const qcel_modefile *mf, const qcel_ctl_ops *ops, uint64_t tick);

/* Operator request. 0 when the mode is now in force (or already was); -ENOENT unknown mode;
   -EINVAL malformed name; -EBUSY refused (the reason is in c->refused). */
int qcel_ctl_operator(qcel_ctl *c, const char *mode, uint64_t tick);
/* Machine state (a token). A state the policy maps demands that mode; any other valid token clears the demand.
   -EINVAL for a malformed token. */
int qcel_ctl_machine(qcel_ctl *c, const char *state, uint64_t tick);
void qcel_ctl_power(qcel_ctl *c, int on_battery, uint64_t tick);
/* Thermal: a temperature (milli-degrees) with the policy's enter and exit thresholds as hysteresis, or the
   device's own HOT flag. Both are ignored when the policy has no thermal section. */
void qcel_ctl_thermal(qcel_ctl *c, uint32_t temp_mc, uint64_t tick);
void qcel_ctl_thermal_flag(qcel_ctl *c, int hot, uint64_t tick);
/* Time passing: lets a switch that was held back by the dwell time or the rate limit go ahead. */
void qcel_ctl_tick(qcel_ctl *c, uint64_t tick);

/* "mode=<m> reason=<r> since=<n> refused=<text>\n"; returns the length or -1 if cap is too small. */
int qcel_ctl_status(const qcel_ctl *c, char *buf, size_t cap);
/* What a client of secpol type `type` gets in the current mode: the mode's values with the profile's overrides,
   one "key = value" per line. -ENOENT when the type has no profile for the mode (the mode's own values apply). */
int qcel_ctl_profile(const qcel_ctl *c, const char *type, char *buf, size_t cap);

#endif
