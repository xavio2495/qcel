#include "server_if.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include "../../lib/libqcel.c"
#include <sys/slog2.h>
#include "../../server/src/hw.h"

static int fd = -1;
static char srv_path[128];
static struct sigevent thermal_ev;
static int have_thermal_ev;
static void (*reconnect_hook)(void);
static unsigned reopen_fails, reopen_skip;
static int in_reconnect;

/* The server was restarted (a supported path) or went away: its descriptor answers like this. */
static int server_gone(int rc)
{
    return rc == EBADF || rc == ESRCH || rc == ENXIO || rc == ENOTCONN || rc == EPIPE;
}

/* One attempt to get the server back. Each call that finds it gone makes at most this one attempt (never a sleep, never a loop, since
   the caller holds the daemon's lock); after REOPEN_FAST consecutive failures only every REOPEN_SLOW-th call tries, so a server that is
   down for good costs one open() a few times a second. Every outcome is logged, a failure on the first and every 50th. On success the
   thermal subscription is renewed on the new descriptor and the daemon's hook re-applies what the server lost. */
#define REOPEN_FAST 600u
#define REOPEN_SLOW 20u
static int reconnect(void)
{
    int f = -1, rc;
    if (in_reconnect || !srv_path[0]) return -1;
    if (reopen_fails >= REOPEN_FAST && ++reopen_skip % REOPEN_SLOW) return -1;
    in_reconnect = 1;
    rc = qcel_open(srv_path, &f);
    if (rc) {
        reopen_fails++;
        if (reopen_fails == 1 || reopen_fails % 50 == 0 || reopen_fails == REOPEN_FAST)
            qcel_log(SLOG2_WARNING, "the server at %s is not answering (%s); %u reconnect attempt(s) failed so far%s", srv_path, strerror(rc),
                     reopen_fails, reopen_fails >= REOPEN_FAST ? ", now trying only occasionally" : "");
        in_reconnect = 0;
        return -1;
    }
    if (fd >= 0) close(fd);
    fd = f;
    qcel_log(SLOG2_INFO, "reconnected to the server at %s after %u failed attempt(s)", srv_path, reopen_fails);
    reopen_fails = 0; reopen_skip = 0;
    if (have_thermal_ev) {
        rc = MsgRegisterEvent(&thermal_ev, fd) == -1 ? errno : qcel_subscribe(fd, QCEL_SUB_THERMAL, &thermal_ev);
        if (rc) qcel_log(SLOG2_WARNING, "the thermal subscription could not be renewed after the reconnect: %s", strerror(rc));
    }
    if (reconnect_hook) reconnect_hook();
    in_reconnect = 0;
    return 0;
}

/* Runs one server call; if the server is gone, reconnects and runs it once more. */
#define SRV_CALL(rc, expr) do { (rc) = (expr); if (server_gone(rc) && reconnect() == 0) (rc) = (expr); } while (0)

void srv_set_reconnect_hook(void (*hook)(void)) { reconnect_hook = hook; }

int srv_open(const char *path)
{
    snprintf(srv_path, sizeof srv_path, "%s", path);
    fd = open(path, O_RDWR);
    return fd < 0 ? errno : 0;
}

/* A cheap call the timer makes every tick, so a restarted server is noticed without waiting for the next operator action. */
void srv_check(void)
{
    qcel_version_t v;
    int rc;
    if (!srv_path[0]) return;
    SRV_CALL(rc, qcel_version(fd, &v));
}

static void to_cfg(qcel_cfg *o, const qcel_ctl_cfg *c)
{
    o->clk_div = c->clk_div;
    o->queue_depth = c->queue_depth;
    o->max_job_cycles = c->max_job_cycles;
    o->batch_window_ns = c->batch_window;
}

int srv_admit(void *ctx, const qcel_ctl_cfg *c, char *why, size_t cap)
{
    qcel_cfg cfg;
    qcel_admit_t a;
    int rc;
    (void)ctx;
    to_cfg(&cfg, c);
    memset(&a, 0, sizeof a);
    SRV_CALL(rc, qcel_admit(fd, &cfg, &a));
    if (rc != 0) { snprintf(why, cap, "the server could not check it (%s)", strerror(rc)); return rc; }
    if (a.result == 0) return 0;
    a.why[sizeof a.why - 1] = '\0';
    snprintf(why, cap, "%s", a.why[0] ? a.why : "a contract would be missed");
    return 1;
}

int srv_apply(void *ctx, const qcel_ctl_cfg *c)
{
    qcel_cfg cfg;
    qcel_config_t now;
    (void)ctx;
    to_cfg(&cfg, c);
    int rc;
    memset(&now, 0, sizeof now);
    SRV_CALL(rc, qcel_config_set(fd, &cfg, &now));
    return rc;
}

int srv_shed(void *ctx, unsigned *n)
{
    uint32_t count = 0;
    int rc;
    (void)ctx;
    SRV_CALL(rc, qcel_shed(fd, &count));
    *n = count;
    return rc;
}

void srv_at_risk(void *ctx, const char *why)
{
    (void)ctx;
    int rc;
    SRV_CALL(rc, qcel_at_risk(fd, why));
    (void)rc;
}

int srv_subscribe_thermal(struct sigevent *ev)
{
    int rc;
    thermal_ev = *ev; have_thermal_ev = 1;   /* kept, to renew the subscription after a reconnect */
    if (MsgRegisterEvent(ev, fd) == -1) return errno;
    SRV_CALL(rc, qcel_subscribe(fd, QCEL_SUB_THERMAL, ev));
    return rc;
}

int srv_thermal(int *hot, uint32_t *temp_mc)
{
    qcel_thermal_t t;
    int rc;
    memset(&t, 0, sizeof t);
    SRV_CALL(rc, qcel_thermal_get(fd, &t));
    if (rc) return rc;
    if (!t.available) return ENODEV;
    *hot = t.hot != 0;
    *temp_mc = t.temp_mc;
    return 0;
}

int srv_push_profiles(const qcel_modefile *mf, const char *mode)
{
    unsigned i;
    int n = 0, rc;

    SRV_CALL(rc, qcel_profile_clear(fd));
    if (rc) return -rc;
    for (i = 0; i < mf->n_profiles; i++) {
        const qcel_md_profile *p = &mf->profile[i];
        qcel_profile_t q;
        if (strcmp(p->mode, mode) != 0) continue;
        memset(&q, 0, sizeof q);
        snprintf(q.type, sizeof q.type, "%s", p->type);
        snprintf(q.mode, sizeof q.mode, "%s", p->mode);
        if (p->has_max_job_cycles) { q.present_mask |= QCEL_PROF_MAX_JOB; q.max_job_cycles = p->max_job_cycles; }
        if (p->has_batch_window) { q.present_mask |= QCEL_PROF_BATCH; q.batch_window_ns = p->batch_window; }
        if (p->has_dma_pool) { q.present_mask |= QCEL_PROF_POOL; snprintf(q.dma_pool, sizeof q.dma_pool, "%s", p->dma_pool); }
        if (p->has_variant) { q.present_mask |= QCEL_PROF_VARIANT; snprintf(q.variant, sizeof q.variant, "%s", p->variant); }
        rc = qcel_profile_set(fd, &q);
        if (rc) return -rc;
        n++;
    }
    return n;
}

int srv_config_line(char *buf, size_t cap)
{
    qcel_config_t c;
    int rc;
    memset(&c, 0, sizeof c);
    SRV_CALL(rc, qcel_config_get(fd, &c));
    if (rc) return rc;
    snprintf(buf, cap, "accel: applied (clk_div=%u queue_depth=%u max_job_cycles=%llu batch_window=%llu blocking=%llu cycles generation=%u)",
             c.cfg.clk_div, c.cfg.queue_depth, (unsigned long long)c.cfg.max_job_cycles,
             (unsigned long long)c.cfg.batch_window_ns, (unsigned long long)c.blocking_cycles, c.generation);
    return 0;
}
