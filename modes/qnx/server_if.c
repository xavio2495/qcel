#include "server_if.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include "../../lib/libqcel.c"

static int fd = -1;

int srv_open(const char *path)
{
    fd = open(path, O_RDWR);
    return fd < 0 ? errno : 0;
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
    rc = qcel_admit(fd, &cfg, &a);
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
    memset(&now, 0, sizeof now);
    return qcel_config_set(fd, &cfg, &now);
}

int srv_shed(void *ctx, unsigned *n)
{
    uint32_t count = 0;
    int rc;
    (void)ctx;
    rc = qcel_shed(fd, &count);
    *n = count;
    return rc;
}

void srv_at_risk(void *ctx, const char *why)
{
    (void)ctx;
    (void)qcel_at_risk(fd, why);
}

int srv_subscribe_thermal(struct sigevent *ev)
{
    if (MsgRegisterEvent(ev, fd) == -1) return errno;
    return qcel_subscribe(fd, QCEL_SUB_THERMAL, ev);
}

int srv_thermal(int *hot, uint32_t *temp_mc)
{
    qcel_thermal_t t;
    int rc;
    memset(&t, 0, sizeof t);
    rc = qcel_thermal_get(fd, &t);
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

    rc = qcel_profile_clear(fd);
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
    rc = qcel_config_get(fd, &c);
    if (rc) return rc;
    snprintf(buf, cap, "accel: applied (clk_div=%u queue_depth=%u max_job_cycles=%llu batch_window=%llu blocking=%llu cycles generation=%u)",
             c.cfg.clk_div, c.cfg.queue_depth, (unsigned long long)c.cfg.max_job_cycles,
             (unsigned long long)c.cfg.batch_window_ns, (unsigned long long)c.blocking_cycles, c.generation);
    return 0;
}
