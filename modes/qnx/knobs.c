#include "knobs.h"
#include <ctype.h>
#include <stdarg.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <unistd.h>

#define MAX_PIDS 8

static void note(qcel_knob_report *r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void note(qcel_knob_report *r, const char *fmt, ...)
{
    va_list ap;
    if (r->n >= QCEL_KNOB_LINES) return;
    va_start(ap, fmt);
    vsnprintf(r->line[r->n].text, QCEL_KNOB_TEXT, fmt, ap);
    va_end(ap);
    r->n++;
}

/* The basename of a process's executable, from the process filesystem. 0 if it cannot be read. */
static int exe_name(pid_t pid, char *out, size_t cap)
{
    char path[48];
    struct { procfs_debuginfo info; char buff[PATH_MAX]; } dbg;
    int fd, rc;
    const char *base, *slash;

    snprintf(path, sizeof path, "/proc/%d/as", (int)pid);
    fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    memset(&dbg, 0, sizeof dbg);
    rc = devctl(fd, DCMD_PROC_MAPDEBUG_BASE, &dbg, sizeof dbg, NULL);
    close(fd);
    if (rc != 0) return 0;
    base = dbg.info.path;
    slash = strrchr(base, '/');
    if (slash) base = slash + 1;
    if (!*base || strlen(base) >= cap) return 0;
    memcpy(out, base, strlen(base) + 1);
    return 1;
}

static unsigned find_pids(const char *name, pid_t *pids, unsigned max)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    unsigned n = 0;

    if (!d) return 0;
    while ((e = readdir(d)) != NULL && n < max) {
        char exe[64];
        const char *p = e->d_name;
        char *end;
        long v;
        if (!isdigit((unsigned char)*p)) continue;
        v = strtol(p, &end, 10);
        if (*end || v < 1 || v == (long)getpid()) continue;
        if (exe_name((pid_t)v, exe, sizeof exe) && !strcmp(exe, name)) pids[n++] = (pid_t)v;
    }
    closedir(d);
    return n;
}

static void ns_to_ts(uint64_t ns, struct timespec *ts)
{
    ts->tv_sec = (time_t)(ns / 1000000000ull);
    ts->tv_nsec = (long)(ns % 1000000000ull);
}

static void apply_one(const qcel_md_sched *s, qcel_knob_report *rep)
{
    pid_t pids[MAX_PIDS];
    unsigned n = find_pids(s->name, pids, MAX_PIDS), i;
    unsigned ok_prio = 0, ok_spor = 0, ok_mask = 0;
    int e_prio = 0, e_spor = 0, e_mask = 0;
    char pc[32], det[96];

    if (n == 0) {
        note(rep, "sched %s: not applied (no process with that name is running)", s->name);
        return;
    }
    for (i = 0; i < n; i++) {
        struct sched_param sp;
        memset(&sp, 0, sizeof sp);
        if (s->sporadic) {
            sp.sched_priority = s->prio;
            sp.sched_ss_low_priority = s->low_prio;
            sp.sched_ss_max_repl = 4;
            ns_to_ts(s->period, &sp.sched_ss_repl_period);
            ns_to_ts(s->budget, &sp.sched_ss_init_budget);
            if (SchedSet(pids[i], 1, SCHED_SPORADIC, &sp) == -1) e_spor = errno; else ok_spor++;
        } else {
            sp.sched_priority = s->prio;
            if (SchedSet(pids[i], 1, SCHED_RR, &sp) == -1) e_prio = errno; else ok_prio++;
        }
        if (s->runmask) {
            /* measured: another process's runmask cannot be changed, even by root */
            if (ThreadCtlExt(pids[i], 1, _NTO_TCTL_RUNMASK, (void *)(uintptr_t)s->runmask) == -1) e_mask = errno; else ok_mask++;
        }
    }
    snprintf(pc, sizeof pc, "%u process%s", n, n == 1 ? "" : "es");
    if (s->sporadic) {
        if (ok_spor) { snprintf(det, sizeof det, "prio %u low %u, %s", s->prio, s->low_prio, pc); note(rep, "sched %s sporadic: applied (%s)", s->name, det); }
        else note(rep, "sched %s sporadic: not applied (%s)", s->name, strerror(e_spor));
    } else {
        if (ok_prio) { snprintf(det, sizeof det, "prio %u, %s", s->prio, pc); note(rep, "sched %s priority: applied (%s)", s->name, det); }
        else note(rep, "sched %s priority: not applied (%s)", s->name, strerror(e_prio));
    }
    if (s->runmask) {
        if (ok_mask) note(rep, "sched %s runmask: applied (mask 0x%x)", s->name, (unsigned)s->runmask);
        else if (e_mask == EPERM) note(rep, "sched %s runmask: not applied (runmask of another process cannot be changed)", s->name);
        else note(rep, "sched %s runmask: not applied (%s)", s->name, strerror(e_mask));
    }
}

void qcel_knobs_apply(const qcel_mode *m, qcel_knob_report *rep)
{
    unsigned i;

    rep->n = 0;
    for (i = 0; i < m->n_sched; i++) apply_one(&m->sched[i], rep);
    /* The CPU operating point is dvfsmgr's. This daemon never changes it itself, with or without a backend. */
    if (m->dvfs[0] && strcmp(m->dvfs, "none") != 0) {
        if (access("/dev/dvfsmgr", F_OK) != 0)
            note(rep, "cpu: not applied (no dvfsmgr backend)");
        else
            note(rep, "cpu: not applied (dvfsmgr is present but its client protocol is not implemented here)");
    } else {
        note(rep, "cpu: nothing requested");
    }
}

int qcel_knobs_render(const qcel_knob_report *rep, char *buf, size_t cap)
{
    size_t len = 0;
    unsigned i;

    if (!buf || !cap) return -1;
    buf[0] = '\0';
    for (i = 0; i < rep->n; i++) {
        size_t l = strlen(rep->line[i].text);
        if (len + l + 2 > cap) { buf[0] = '\0'; return -1; }
        memcpy(buf + len, rep->line[i].text, l);
        len += l;
        buf[len++] = '\n';
        buf[len] = '\0';
    }
    return (int)len;
}
