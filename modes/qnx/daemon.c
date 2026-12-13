/*
 * qcel-modes: the daemon that decides which operating mode the accelerator and the scheduling around it are in.
 *
 *   /dev/qcel/mode            read: "mode=<m> reason=<r> since=<n> refused=<text>" then what each knob did
 *                             write: a mode name (the configured operator only)
 *   /dev/qcel/profile         read: the effective profile of the calling client
 *   /dev/qcel/profiles/<type> read: the effective profile of a secpol type in the current mode
 *   /dev/qcel/modes-in        write (root): thermal / hot / power / machine / tick / serial / fake lines
 *
 * Every input is hostile: the mode file, a write to the nodes, a serial line. The decisions live in modes/ctl.c, which
 * has no QNX headers; this file is the resource manager, the clock, the serial reader and the knobs around it.
 * The daemon never changes the CPU operating point itself (that is dvfsmgr's) and says so per mode.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/slog2.h>
#include <secpol/secpol.h>
#include "../ctl.h"
#include "../serial.h"
#include "knobs.h"
#include "server_if.h"
#include "../profset.h"
#include "../../server/src/hw.h"

#define MSG_MAX 1024
#define WRITE_MAX 255
#define TEXT_MAX 4096

enum { N_MODE, N_PROFILE_SELF, N_PROFILE_TYPE, N_INPUT };

typedef struct { iofunc_attr_t attr; int kind; char type[QCEL_MD_TYPE_LEN]; } qnode;

static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static qcel_modefile mf;
static qcel_ctl ctl;
static qcel_ser ser;
static qcel_knob_report krep;
static uint64_t tick, seen_seq;

static struct {
    int manual;                 /* ticks come only from "tick" lines: deterministic, for tests */
    unsigned tick_ms;
    int fake;                   /* a built-in stand-in for the server's knob interface */
    char serial[64];
    char operator_type[QCEL_MD_TYPE_LEN];
    char server[64];            /* the real server's device node; empty: use the built-in stand-in or nothing */
} cfg = { 0, 100, 0, "", "", "" };

/* ---- the server seam ----
   With --server the ops talk to the real server (server_if.c). The built-in stand-in below, which also lets a test
   feed the daemon made-up contracts, exists only in test builds: a production daemon has no way to be fed fabricated
   readings, not even by root. */
#ifdef QCEL_TEST_HOOKS
static struct {
    uint64_t limit;             /* admit refuses a job limit above this, 0 = no contract */
    int shed_fixes;
    unsigned fail_at, calls, steps, shed_total, risks;
    qcel_ctl_cfg last;
} fk;

static int op_admit(void *ctx, const qcel_ctl_cfg *c, char *why, size_t cap)
{
    (void)ctx;
    if (cfg.fake && fk.limit && c->max_job_cycles > fk.limit) {
        snprintf(why, cap, "contract ctl-loop (period 10 ms) would miss: job limit %llu exceeds %llu",
                 (unsigned long long)c->max_job_cycles, (unsigned long long)fk.limit);
        return 1;
    }
    return 0;
}

static int op_apply(void *ctx, const qcel_ctl_cfg *c)
{
    (void)ctx;
    fk.calls++;
    if (fk.fail_at && fk.calls == fk.fail_at) return EIO;
    fk.steps++;
    fk.last = *c;
    return 0;
}

static int op_shed(void *ctx, unsigned *n)
{
    (void)ctx;
    *n = 2;
    fk.shed_total += *n;
    if (fk.shed_fixes) fk.limit = 0;
    return 0;
}

static void op_risk(void *ctx, const char *why)
{
    (void)ctx;
    fk.risks++;
    qcel_log(SLOG2_ERROR, "DEADLINE_AT_RISK: %s", why);
}
#endif

static void op_log(void *ctx, int level, const char *msg)
{
    (void)ctx;
    qcel_log(level == QCEL_LOG_ERROR ? SLOG2_ERROR : level == QCEL_LOG_WARN ? SLOG2_WARNING : SLOG2_INFO, "%s", msg);
}

/* The server applies per-client overrides itself: it is given the current mode's profiles every time the mode changes.
   dma_pool is stored there but has nothing to apply to yet, so it is reported as not applied. */
static char prof_note[160];

static void push_profiles(void)
{
    int n;
    if (!cfg.server[0]) { snprintf(prof_note, sizeof prof_note, "profiles: not pushed (no server connection)"); return; }
    n = srv_push_profiles(&mf, mf.mode[ctl.cur].name);
    if (n < 0) {
        snprintf(prof_note, sizeof prof_note, "profiles: not applied (%s)", strerror(-n));
        qcel_log(SLOG2_WARNING, "pushing the profiles of mode %s failed: %s", mf.mode[ctl.cur].name, strerror(-n));
    } else {
        unsigned i, pool = 0;
        for (i = 0; i < mf.n_profiles; i++)
            if (!strcmp(mf.profile[i].mode, mf.mode[ctl.cur].name) && mf.profile[i].has_dma_pool) pool++;
        snprintf(prof_note, sizeof prof_note, "profiles: applied (%d for this mode)%s", n,
                 pool ? "; dma_pool not applied (stored, no consumer yet)" : "");
    }
}

/* The server was restarted and is back on its defaults: give it again the configuration in force and the current mode's profiles.
   Runs inside a server call, with the daemon's lock held. */
static void on_server_back(void)
{
    int rc;
    if (!cfg.server[0]) return;
    rc = srv_apply(NULL, &ctl.cfg);
    qcel_log(rc ? SLOG2_ERROR : SLOG2_INFO, "after the server restart: configuration of mode %s %s%s%s", mf.mode[ctl.cur].name,
             rc ? "could not be re-applied (" : "re-applied", rc ? strerror(rc) : "", rc ? ")" : "");
    push_profiles();
}

/* ---- the signed profile set ---- */
static char ps_note[300];
static uint64_t ps_version;
static dispatch_t *g_dpp;
static resmgr_attr_t g_ra;
static resmgr_connect_funcs_t g_cf;
static resmgr_io_funcs_t g_io;
static char typed[QCEL_MD_MAX_PROFILES][QCEL_MD_TYPE_LEN];
static unsigned n_typed;
static int attach(dispatch_t *dpp, resmgr_attr_t *ra, resmgr_connect_funcs_t *cf, resmgr_io_funcs_t *io,
                  const char *path, int kind, mode_t perm, const char *type);

/* One read-only node per secpol type that has a profile; new types appear when a signed set brings them. */
static void attach_types(void)
{
    unsigned i, j;
    for (i = 0; i < mf.n_profiles; i++) {
        char path[128];
        int seen = 0;
        for (j = 0; j < n_typed; j++) if (!strcmp(typed[j], mf.profile[i].type)) seen = 1;
        if (seen || n_typed == QCEL_MD_MAX_PROFILES) continue;
        snprintf(path, sizeof path, "/dev/qcel/profiles/%s", mf.profile[i].type);
        if (attach(g_dpp, &g_ra, &g_cf, &g_io, path, N_PROFILE_TYPE, 0444, mf.profile[i].type) == 0)
            snprintf(typed[n_typed++], sizeof typed[0], "%s", mf.profile[i].type);
    }
}

/* Loads the signed set named by the policy. Any refusal is logged with its reason and the set already in force stays:
   the daemon never runs on a profile it could not verify. Lock held. Returns 0 if a new set is now in force. */
static int profiles_reload(void)
{
    static qcel_modefile out;
    char why[240];
    uint64_t ver = 0;
    int rc;

    if (!mf.has_policy || !mf.policy.has_profile_set) {
        snprintf(ps_note, sizeof ps_note, "profile set: none configured");
        return -1;
    }
    rc = qcel_ps_load(&mf.policy, &mf, qcel_ed25519_verify, &out, &ver, why, sizeof why);
    if (rc != QCEL_PS_OK) {
        qcel_log(rc == QCEL_PS_E_ROLLBACK ? SLOG2_WARNING : SLOG2_ERROR, "signed profile set: %s", why);
        if (ps_version) snprintf(ps_note, sizeof ps_note, "profile set: version %llu in force; last refusal: %.200s", (unsigned long long)ps_version, why);
        else snprintf(ps_note, sizeof ps_note, "profile set: none in force; last refusal: %.200s", why);
        return -1;
    }
    memcpy(mf.profile, out.profile, sizeof mf.profile);
    mf.n_profiles = out.n_profiles;
    ps_version = ver;
    snprintf(ps_note, sizeof ps_note, "profile set: version %llu in force (%u profiles)", (unsigned long long)ver, mf.n_profiles);
    qcel_log(SLOG2_INFO, "signed profile set: %s", why);
    push_profiles();
    attach_types();
    return 0;
}

/* Whatever changed the mode in force, the knobs follow. Lock held. */
static void after_input(void)
{
    if (ctl.seq != seen_seq) {
        seen_seq = ctl.seq;
        qcel_knobs_apply(&mf.mode[ctl.cur], &krep);
        push_profiles();
    }
}

static void do_tick(unsigned n)
{
    tick += n;
    qcel_ser_refill(&ser);
    qcel_ctl_tick(&ctl, tick);
    after_input();
}

static void on_ser_events(const qcel_ser_event *ev, unsigned n)
{
    unsigned i;
    for (i = 0; i < n; i++) {
        if (ev[i].kind == QCEL_SER_STATE) (void)qcel_ctl_machine(&ctl, ev[i].arg, tick);
        else if (ev[i].kind == QCEL_SER_POWER) qcel_ctl_power(&ctl, !strcmp(ev[i].arg, "battery"), tick);
    }
    after_input();
}

/* ---- text for the nodes ---- */

static int render_status(char *buf, size_t cap)
{
    int n = qcel_ctl_status(&ctl, buf, cap), m;
    char acc[200];

    if (n < 0) return -1;
    if (cfg.server[0]) {
        if (srv_config_line(acc, sizeof acc - 2) != 0) snprintf(acc, sizeof acc, "accel: not applied (the server did not answer)");
        strcat(acc, "\n");
    }
#ifdef QCEL_TEST_HOOKS
    else if (cfg.fake)
        snprintf(acc, sizeof acc, "accel: applied (clk_div=%u queue_depth=%u max_job_cycles=%llu batch_window=%llu) steps=%u\n",
                 fk.last.clk_div, fk.last.queue_depth, (unsigned long long)fk.last.max_job_cycles,
                 (unsigned long long)fk.last.batch_window, fk.steps);
#endif
    else
        snprintf(acc, sizeof acc, "accel: not applied (no server connection: start with --server)\n");
    if ((size_t)n + strlen(acc) + 1 > cap) return -1;
    memcpy(buf + n, acc, strlen(acc) + 1);
    n += (int)strlen(acc);
    m = qcel_knobs_render(&krep, buf + n, cap - (size_t)n);
    if (m < 0) return -1;
    n += m;
    if (mf.has_policy && mf.policy.has_profile_set) {
        char f[320];
        snprintf(f, sizeof f, "%s\n", ps_note);
        if ((size_t)n + strlen(f) + 1 > cap) return -1;
        memcpy(buf + n, f, strlen(f) + 1);
        n += (int)strlen(f);
    }
    if (cfg.server[0]) {
        char f[200];
        snprintf(f, sizeof f, "%s\n", prof_note);
        if ((size_t)n + strlen(f) + 1 > cap) return -1;
        memcpy(buf + n, f, strlen(f) + 1);
        n += (int)strlen(f);
    }
#ifdef QCEL_TEST_HOOKS
    if (cfg.fake) {
        char f[120];
        snprintf(f, sizeof f, "fake-server: shed=%u at_risk=%u\n", fk.shed_total, fk.risks);
        if ((size_t)n + strlen(f) + 1 > cap) return -1;
        memcpy(buf + n, f, strlen(f) + 1);
        n += (int)strlen(f);
    }
#endif
    return n;
}

/* The caller's effective user id, or -1. */
static long caller_uid(const resmgr_context_t *ctp)
{
    struct _client_info ci;
    if (ConnectClientInfo(ctp->info.scoid, &ci, 0) == -1) return -1;
    return (long)ci.cred.euid;
}

/* The secpol type name of the caller, or "uid_<n>" when there is no policy (the fallback key for profiles). */
static void caller_type(const resmgr_context_t *ctp, char *out, size_t cap)
{
    out[0] = '\0';
    if (ctp->info.type_id) {
        secpol_file_t *p = secpol_open(NULL, 0);
        const char *nm = p ? secpol_get_type_name(p, ctp->info.type_id) : NULL;
        if (nm && strlen(nm) < cap) snprintf(out, cap, "%s", nm);
        if (p) secpol_close(p);
    }
    if (!out[0]) snprintf(out, cap, "uid_%ld", caller_uid(ctp));
}

static int render_profile(const char *type, char *buf, size_t cap)
{
    int n = qcel_ctl_profile(&ctl, type, buf, cap);
    if (n == -ENOENT)
        n = snprintf(buf, cap, "type = %s\nmode = %s\nno profile for this type in this mode: the mode's own values apply\n",
                     type, mf.mode[ctl.cur].name);
    return n < 0 || (size_t)n >= cap ? -1 : n;
}

/* ---- the nodes ---- */

static int io_read(resmgr_context_t *ctp, io_read_t *msg, void *vocb)
{
    iofunc_ocb_t *ocb = vocb;
    static char text[TEXT_MAX];
    qnode *nd = (qnode *)ocb->attr;
    int n, status;
    size_t off, left;

    if ((status = iofunc_read_verify(ctp, msg, ocb, NULL)) != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    if (nd->kind == N_INPUT) return EBADF;
    pthread_mutex_lock(&lk);
    if (nd->kind == N_MODE) {
        n = render_status(text, sizeof text);
    } else if (nd->kind == N_PROFILE_SELF) {
        char type[QCEL_MD_TYPE_LEN];
        caller_type(ctp, type, sizeof type);
        n = render_profile(type, text, sizeof text);
    } else {
        n = render_profile(nd->type, text, sizeof text);
    }
    pthread_mutex_unlock(&lk);
    if (n < 0) return EIO;
    off = (size_t)ocb->offset;
    left = off < (size_t)n ? (size_t)n - off : 0;
    if (left > msg->i.nbytes) left = msg->i.nbytes;
    if (left) {
        MsgReply(ctp->rcvid, (int)left, text + off, left);
        ocb->offset += (off64_t)left;
        return _RESMGR_NOREPLY;
    }
    _IO_SET_READ_NBYTES(ctp, 0);
    return _RESMGR_NPARTS(0);
}

/* digits only, at most 10 of them */
static int to_uint(const char *s, unsigned long long *v)
{
    size_t n = strlen(s), i;
    if (n == 0 || n > 10) return 0;
    *v = 0;
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        *v = *v * 10 + (unsigned)(s[i] - '0');
    }
    return 1;
}

/* One command per line, single spaces, nothing else:
     tick | tick N | thermal MC | hot 0|1 | power battery|mains | machine STATE | serial LINE | fake limit|shed-fixes|fail-apply N */
static int input_line(char *l)
{
    char *tok[4], *p = l;
    unsigned nt = 0;
    unsigned long long v;

    if (!strncmp(l, "serial ", 7)) {                           /* the rest is a serial line, checked by its own parser */
        qcel_ser_event ev[QCEL_SER_BURST] = { { 0, { 0 } } };
        size_t n = strlen(l + 7);
        char line[QCEL_SER_LINE + 2];
        if (n == 0 || n >= QCEL_SER_LINE) return EINVAL;
        memcpy(line, l + 7, n);
        line[n] = '\n';
        on_ser_events(ev, qcel_ser_feed(&ser, (const uint8_t *)line, n + 1, ev, QCEL_SER_BURST));
        return 0;
    }
    while (*p) {
        if (nt == 4) return EINVAL;
        tok[nt++] = p;
        while (*p && *p != ' ') p++;
        if (*p == ' ') {
            *p++ = '\0';
            if (*p == ' ' || *p == '\0') return EINVAL;       /* a doubled or trailing space */
        }
    }
    if (nt == 0) return EINVAL;
    if (nt == 2 && !strcmp(tok[0], "profiles") && !strcmp(tok[1], "reload")) return profiles_reload() == 0 ? 0 : EACCES;
#ifdef QCEL_TEST_HOOKS
    if (cfg.manual && nt == 1 && !strcmp(tok[0], "tick")) { do_tick(1); return 0; }
    if (cfg.manual && nt == 2 && !strcmp(tok[0], "tick")) {
        if (!to_uint(tok[1], &v) || v < 1 || v > 1000) return EINVAL;
        do_tick((unsigned)v);
        return 0;
    }
#endif
    if (nt == 2 && !strcmp(tok[0], "thermal")) {
        if (!to_uint(tok[1], &v) || v > 0xffffffffull) return EINVAL;
        qcel_ctl_thermal(&ctl, (uint32_t)v, tick);
    } else if (nt == 2 && !strcmp(tok[0], "hot")) {
        if (strcmp(tok[1], "0") && strcmp(tok[1], "1")) return EINVAL;
        qcel_ctl_thermal_flag(&ctl, tok[1][0] == '1', tick);
    } else if (nt == 2 && !strcmp(tok[0], "power")) {
        if (strcmp(tok[1], "battery") && strcmp(tok[1], "mains")) return EINVAL;
        qcel_ctl_power(&ctl, !strcmp(tok[1], "battery"), tick);
    } else if (nt == 2 && !strcmp(tok[0], "machine")) {
        if (qcel_ctl_machine(&ctl, tok[1], tick) == -EINVAL) return EINVAL;
#ifdef QCEL_TEST_HOOKS
    } else if (nt == 3 && !strcmp(tok[0], "fake") && cfg.fake) {
        if (!to_uint(tok[2], &v)) return EINVAL;
        if (!strcmp(tok[1], "limit")) fk.limit = v;
        else if (!strcmp(tok[1], "shed-fixes")) fk.shed_fixes = v != 0;
        else if (!strcmp(tok[1], "fail-apply")) fk.fail_at = fk.calls + (unsigned)v;   /* the Nth apply from now fails */
        else return EINVAL;
        return 0;
#endif
    } else {
        return EINVAL;
    }
    after_input();
    return 0;
}

static int may_set_mode(const resmgr_context_t *ctp)
{
    long uid = caller_uid(ctp);
    if (mf.has_policy && mf.policy.has_operator_uid && uid >= 0 && (uint32_t)uid == mf.policy.operator_uid) return 1;
    if (cfg.operator_type[0] && ctp->info.type_id) {
        secpol_file_t *p = secpol_open(NULL, 0);
        const char *nm = p ? secpol_get_type_name(p, ctp->info.type_id) : NULL;
        int ok = nm && !strcmp(nm, cfg.operator_type);
        if (p) secpol_close(p);
        return ok;
    }
    return 0;
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, void *vocb)
{
    iofunc_ocb_t *ocb = vocb;
    qnode *nd = (qnode *)ocb->attr;
    char buf[WRITE_MAX + 1], *l, *nl;
    size_t n;
    int status, rc = 0;

    if ((status = iofunc_write_verify(ctp, msg, ocb, NULL)) != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    if (nd->kind != N_MODE && nd->kind != N_INPUT) return EBADF;
    n = msg->i.nbytes;
    if (n == 0 || n > WRITE_MAX) return EINVAL;
    if (resmgr_msgread(ctp, buf, n, sizeof msg->i) != (int)n) return EIO;
    buf[n] = '\0';
    if (memchr(buf, '\0', n)) return EINVAL;                    /* NUL inside the message */
    if (nd->kind == N_MODE ? !may_set_mode(ctp) : caller_uid(ctp) != 0) return EPERM;

    pthread_mutex_lock(&lk);
    if (nd->kind == N_MODE) {
        size_t m = n;
        if (m && buf[m - 1] == '\n') buf[--m] = '\0';
        rc = qcel_ctl_operator(&ctl, buf, tick);
        rc = rc == 0 ? 0 : rc == -ENOENT ? ENOENT : rc == -EBUSY ? EBUSY : rc == -EINVAL ? EINVAL : EIO;
        after_input();
    } else {
        for (l = buf; l && *l && !rc;) {                          /* one command per line */
            nl = strchr(l, '\n');
            if (nl) *nl = '\0';
            if (*l) rc = input_line(l);
            l = nl ? nl + 1 : NULL;
        }
    }
    pthread_mutex_unlock(&lk);
    if (rc) return rc;
    _IO_SET_WRITE_NBYTES(ctp, (int)n);
    return _RESMGR_NPARTS(0);
}

/* The server's THERMAL pulse: the device crossed a threshold. Read the state, not the pulse. */
static int on_thermal_pulse(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    int hot = 0;
    uint32_t temp = 0;
    (void)ctp; (void)code; (void)flags; (void)handle;
    pthread_mutex_lock(&lk);   /* held across the server call: a reconnect inside it re-applies the configuration */
    if (srv_thermal(&hot, &temp) != 0) { pthread_mutex_unlock(&lk); return 0; }
    qcel_ctl_thermal_flag(&ctl, hot, tick);
    after_input();
    pthread_mutex_unlock(&lk);
    return 0;
}

/* ---- threads: the clock and the serial line ---- */

static void *timer_thread(void *arg)
{
    struct timespec ts;
    (void)arg;
    ts.tv_sec = cfg.tick_ms / 1000;
    ts.tv_nsec = (long)(cfg.tick_ms % 1000) * 1000000L;
    for (;;) {
        nanosleep(&ts, NULL);
        pthread_mutex_lock(&lk);
        if (cfg.server[0]) srv_check();   /* notices a restarted server */
        do_tick(1);
        pthread_mutex_unlock(&lk);
    }
    return NULL;
}

static void *serial_thread(void *arg)
{
    int fd;
    struct termios t;
    uint8_t b[64];
    ssize_t n;
    (void)arg;

    fd = open(cfg.serial, O_RDWR | O_NOCTTY);
    if (fd < 0) { qcel_log(SLOG2_WARNING, "serial %s: %s: machine-state input is off", cfg.serial, strerror(errno)); return NULL; }
    if (tcgetattr(fd, &t) == 0) {
        cfmakeraw(&t);
        cfsetispeed(&t, B115200);
        cfsetospeed(&t, B115200);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        (void)tcsetattr(fd, TCSANOW, &t);
    }
    {   /* anyone who can write this device can fake a button press: say so loudly if that is possible */
        struct stat st;
        if (fstat(fd, &st) == 0) {
            if (st.st_mode & (S_IWGRP | S_IWOTH))
                qcel_log(SLOG2_WARNING, "serial %s is writable by others (mode %04o): any local process could fake a machine state; "
                         "make it owner-only", cfg.serial, (unsigned)(st.st_mode & 07777));
            if (st.st_uid != geteuid())
                qcel_log(SLOG2_WARNING, "serial %s belongs to uid %u, not to this daemon (uid %u)", cfg.serial, (unsigned)st.st_uid, (unsigned)geteuid());
        }
    }
    qcel_log(SLOG2_INFO, "serial %s: listening for machine-state lines", cfg.serial);
    while ((n = read(fd, b, sizeof b)) > 0) {
        qcel_ser_event ev[QCEL_SER_BURST];
        unsigned got;
        pthread_mutex_lock(&lk);
        got = qcel_ser_feed(&ser, b, (size_t)n, ev, QCEL_SER_BURST);
        on_ser_events(ev, got);
        pthread_mutex_unlock(&lk);
    }
    qcel_log(SLOG2_WARNING, "serial %s closed: machine-state input is off", cfg.serial);
    close(fd);
    return NULL;
}

/* ---- start ---- */

static int slurp(const char *path, char *buf, size_t cap, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return errno;
    *len = fread(buf, 1, cap + 1, f);
    fclose(f);
    return *len > cap ? EFBIG : 0;
}

/* One node per path, for the life of the process: static storage, nothing to free. */
#define MAX_NODES (4 + QCEL_MD_MAX_PROFILES)
static qnode nodes[MAX_NODES];
static unsigned n_nodes;

static int attach(dispatch_t *dpp, resmgr_attr_t *ra, resmgr_connect_funcs_t *cf, resmgr_io_funcs_t *io,
                  const char *path, int kind, mode_t perm, const char *type)
{
    qnode *nd;
    if (n_nodes == MAX_NODES) return -ENOSPC;
    nd = &nodes[n_nodes++];
    nd->kind = kind;
    if (type) snprintf(nd->type, sizeof nd->type, "%s", type);
    iofunc_attr_init(&nd->attr, S_IFCHR | perm, NULL, NULL);
    nd->attr.uid = 0;
    nd->attr.gid = 0;
    if (resmgr_attach(dpp, ra, path, _FTYPE_ANY, 0, cf, io, &nd->attr) == -1) {
        qcel_log(SLOG2_ERROR, "attach %s: %s", path, strerror(errno));
        return -errno;
    }
    return 0;
}

int main(int argc, char **argv)
{
    static char text[QCEL_MD_MAX_FILE + 1];   /* one spare byte: reading one more than the limit shows a file is too big */
    const char *file = NULL;
    size_t len = 0;
    unsigned line = 0, i;
    int rc;
#ifdef QCEL_TEST_HOOKS
    qcel_ctl_ops ops = { NULL, op_admit, op_apply, op_shed, op_risk, op_log };
#else
    qcel_ctl_ops ops = { NULL, NULL, NULL, NULL, NULL, op_log };
#endif
    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t io;
    resmgr_attr_t ra = { 0 };
    dispatch_t *dpp;
    dispatch_context_t *dc;
    pthread_t th;

    for (i = 1; i < (unsigned)argc; i++) {
        if (!strcmp(argv[i], "--modes") && i + 1 < (unsigned)argc) file = argv[++i];
#ifdef QCEL_TEST_HOOKS
        else if (!strcmp(argv[i], "--manual-ticks")) cfg.manual = 1;
        else if (!strcmp(argv[i], "--fake-server")) cfg.fake = 1;
#endif
        else if (!strcmp(argv[i], "--server") && i + 1 < (unsigned)argc) snprintf(cfg.server, sizeof cfg.server, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--tick-ms") && i + 1 < (unsigned)argc) cfg.tick_ms = (unsigned)strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--serial") && i + 1 < (unsigned)argc) snprintf(cfg.serial, sizeof cfg.serial, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--operator-type") && i + 1 < (unsigned)argc) snprintf(cfg.operator_type, sizeof cfg.operator_type, "%s", argv[++i]);
        else {
            fprintf(stderr, "usage: qcel-modes [--modes file] [--server /dev/qcel/0] [--tick-ms N] [--serial dev] [--operator-type T]\n");
            return 2;
        }
    }
    if (cfg.tick_ms < 10 || cfg.tick_ms > 60000) cfg.tick_ms = 100;
    setvbuf(stderr, NULL, _IOLBF, 0);
    qcel_log_init();

    if (file && (rc = slurp(file, text, QCEL_MD_MAX_FILE, &len)) != 0) { fprintf(stderr, "qcel-modes: %s: %s\n", file, strerror(rc)); return 2; }
    rc = qcel_modes_load(file ? text : NULL, file ? len : 0, &mf, &line);
    if (rc) { fprintf(stderr, "qcel-modes: %s: mode file error %d at line %u\n", file ? file : "(built-in)", rc, line); return 2; }
#ifdef QCEL_TEST_HOOKS
    if (cfg.server[0] && cfg.fake) { fprintf(stderr, "qcel-modes: --server and --fake-server exclude each other\n"); return 2; }
#endif
    if (cfg.server[0]) {
        rc = srv_open(cfg.server);
        if (rc) { fprintf(stderr, "qcel-modes: cannot open %s: %s\n", cfg.server, strerror(rc)); return 1; }
        ops.admit = srv_admit; ops.apply = srv_apply; ops.shed = srv_shed; ops.at_risk = srv_at_risk;
        srv_set_reconnect_hook(on_server_back);
    }
    /* Profiles come only from a signed set. A production daemon takes no profile tables from the mode file at all; a test
       build does, for the tests that predate signing, but never alongside a configured signed set. */
#ifdef QCEL_TEST_HOOKS
    if (mf.has_policy && mf.policy.has_profile_set && mf.n_profiles) {
#else
    if (mf.n_profiles) {
#endif
        fprintf(stderr, "qcel-modes: %s: profile tables in the mode file are not signed; they come from a signed set (policy profiles.*)\n",
                file ? file : "(built-in)");
        return 2;
    }
    qcel_ser_init(&ser);
    rc = qcel_ctl_init(&ctl, &mf, &ops, 0);
    if (rc) { fprintf(stderr, "qcel-modes: cannot start: %d\n", rc); return 1; }
    seen_seq = ctl.seq;
    qcel_knobs_apply(&mf.mode[ctl.cur], &krep);
    push_profiles();

    dpp = dispatch_create();
    if (!dpp) { fprintf(stderr, "qcel-modes: dispatch_create: %s\n", strerror(errno)); return 1; }
    ra.nparts_max = 1;
    ra.msg_max_size = MSG_MAX;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &io);
    io.read = io_read;
    io.write = io_write;
    if (attach(dpp, &ra, &cf, &io, "/dev/qcel/mode", N_MODE, 0644, NULL) ||
        attach(dpp, &ra, &cf, &io, "/dev/qcel/profile", N_PROFILE_SELF, 0444, NULL) ||
        attach(dpp, &ra, &cf, &io, "/dev/qcel/modes-in", N_INPUT, 0200, NULL))
        return 1;
    g_dpp = dpp; g_ra = ra; g_cf = cf; g_io = io;
    pthread_mutex_lock(&lk);
    if (mf.has_policy && mf.policy.has_profile_set) (void)profiles_reload();   /* a refusal is logged; the daemon starts without profiles */
    attach_types();
    pthread_mutex_unlock(&lk);
    if (cfg.server[0]) {                                        /* the device's THERMAL interrupt, as a pulse on our own channel */
        struct sigevent ev;
        int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, on_thermal_pulse, NULL);
        int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
        if (code == -1 || coid == -1) { qcel_log(SLOG2_ERROR, "cannot set up the thermal pulse: %s", strerror(errno)); return 1; }
        SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, code, 0);
        rc = srv_subscribe_thermal(&ev);
        if (rc) qcel_log(SLOG2_WARNING, "no thermal input from the server (%s)", strerror(rc));
        else {
            int hot = 0;
            uint32_t temp = 0;
            if (srv_thermal(&hot, &temp) == 0) { qcel_ctl_thermal_flag(&ctl, hot, tick); after_input(); }
        }
    }
    signal(SIGPIPE, SIG_IGN);
    if (!cfg.manual && pthread_create(&th, NULL, timer_thread, NULL) == 0) pthread_detach(th);
    if (cfg.serial[0] && pthread_create(&th, NULL, serial_thread, NULL) == 0) pthread_detach(th);
#ifdef QCEL_TEST_HOOKS
    qcel_log(SLOG2_INFO, "qcel-modes: serving /dev/qcel/mode in mode %s%s%s", mf.mode[ctl.cur].name,
             cfg.manual ? ", manual ticks" : "", cfg.fake ? ", fake server" : "");
#else
    qcel_log(SLOG2_INFO, "qcel-modes: serving /dev/qcel/mode in mode %s", mf.mode[ctl.cur].name);
#endif

    dc = dispatch_context_alloc(dpp);
    for (;;) {
        dc = dispatch_block(dc);
        if (!dc) { if (errno == EINTR) continue; break; }
        dispatch_handler(dc);
    }
    return 1;
}
