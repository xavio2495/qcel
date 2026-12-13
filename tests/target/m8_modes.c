/*
 * Accelerator modes on the server (ABI 1.2): knobs applied at job boundaries, contracts and admission,
 * shedding, subscriptions, and who may call what. Run as `m8_modes` (the controller: uid 0 in the test
 * manifest) and as `on -u 1234 m8_modes eperm` (anyone else). One "M8 <check>: PASS|FAIL" line each.
 */
#include "qtest.h"
#include <sys/wait.h>

static int failures;

static void report(const char *name, int ok, const char *detail)
{
    printf("M8 %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

/* A subscription pulse channel for this process. */
static int pulse_setup(int fd, uint32_t kind, int *chid, uint32_t *rc_out)
{
    struct sigevent ev;
    int coid;
    *chid = ChannelCreate(_NTO_CHF_PRIVATE);
    coid = ConnectAttach(0, 0, *chid, _NTO_SIDE_CHANNEL, 0);
    if (*chid == -1 || coid == -1) return -1;
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, _PULSE_CODE_MINAVAIL + 5, 0);
    if (MsgRegisterEvent(&ev, fd) == -1) return -1;
    *rc_out = (uint32_t)qcel_subscribe(fd, kind, &ev);
    return 0;
}

/* Receives pulses until none arrives for `ns`; returns how many. A bounded wait that detects absence. */
static unsigned drain_pulses(int chid, uint64_t first_ns, uint64_t idle_ns)
{
    unsigned n = 0;
    uint64_t ns = first_ns;
    for (;;) {
        struct _pulse p;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &ns, NULL);
        if (MsgReceivePulse(chid, &p, sizeof p, NULL) != 0) break;
        n++;
        ns = idle_ns;
    }
    return n;
}

static int eperm_mode(int fd)
{
    qcel_cfg cfg = { 1, 1, 1000, 0 };
    qcel_config_t now;
    qcel_admit_t ad;
    qcel_profile_t pr;
    uint32_t cnt, r;
    int chid;
    struct qbuf in, out;
    int ok;
    char msg[64];

    memset(&pr, 0, sizeof pr);
    strcpy(pr.type, "x");
    report("config-set-refused", qcel_config_set(fd, &cfg, &now) == EPERM, "");
    report("admit-refused", qcel_admit(fd, &cfg, &ad) == EPERM, "");
    report("shed-refused", qcel_shed(fd, &cnt) == EPERM, "");
    report("at-risk-refused", qcel_at_risk(fd, "x") == EPERM, "");
    report("profile-set-refused", qcel_profile_set(fd, &pr) == EPERM, "");
    report("profile-clear-refused", qcel_profile_clear(fd) == EPERM, "");
    ok = pulse_setup(fd, QCEL_SUB_THERMAL, &chid, &r) == 0;
    snprintf(msg, sizeof msg, "rc %u", r);
    report("thermal-subscribe-refused", ok && r == EPERM, msg);
    report("config-get-allowed", qcel_config_get(fd, &now) == 0, "");
    ok = pulse_setup(fd, QCEL_SUB_AT_RISK, &chid, &r) == 0 && r == 0;
    report("at-risk-subscribe-allowed", ok, "");
    if (qbuf_new(fd, &in, 4096) || qbuf_new(fd, &out, 4096)) return 2;
    report("jobs-still-run", run_relu(fd, &in, &out, &ok) == QCEL_E_OK && ok, "");
    printf("M8 result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}

int main(int argc, char **argv)
{
    int fd, fd2, chid, ok, rc;
    qcel_caps_t caps0, caps;
    qcel_config_t cur, now;
    qcel_cfg cfg;
    struct qbuf in, out;
    char msg[160];

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (qcel_open("/dev/qcel/0", &fd) || qcel_open("/dev/qcel/0", &fd2)) { printf("M8 setup: FAIL open\n"); return 2; }
    if (argc > 1 && !strcmp(argv[1], "eperm")) return eperm_mode(fd);
    if (qbuf_new(fd, &in, 4096) || qbuf_new(fd, &out, 4096) || qcel_caps(fd, &caps0) || qcel_config_get(fd, &cur)) { printf("M8 setup: FAIL\n"); return 2; }

    /* the starting configuration is the manifest's, and B follows it */
    snprintf(msg, sizeof msg, "depth %u max %llu B %llu cycles", cur.cfg.queue_depth, (unsigned long long)cur.cfg.max_job_cycles, (unsigned long long)cur.blocking_cycles);
    report("initial-config", cur.cfg.clk_div == 1 && cur.cfg.queue_depth == 4 && cur.cfg.max_job_cycles == 2000000 && cur.blocking_cycles == 8000000 && cur.pending == 0, msg);

    /* each knob, one at a time: CAPS and B follow, jobs keep running correctly */
    {
        qcel_cfg steps[4];
        unsigned k;
        steps[0] = cur.cfg; steps[0].queue_depth = 1;
        steps[1] = steps[0]; steps[1].max_job_cycles = 1000000;
        steps[2] = steps[1]; steps[2].clk_div = 4;
        steps[3] = steps[2]; steps[3].batch_window_ns = 0;
        for (k = 0; k < 4; k++) {
            uint32_t gen_before = cur.generation;
            rc = qcel_config_set(fd, &steps[k], &now);
            ok = rc == 0 && now.generation == gen_before + (memcmp(&steps[k], &cur.cfg, sizeof cur.cfg) != 0) &&
                 !memcmp(&now.cfg, &steps[k], sizeof now.cfg) && qcel_caps(fd, &caps) == 0 &&
                 caps.queue_depth == steps[k].queue_depth && caps.max_job_cycles == steps[k].max_job_cycles && caps.blocking_cycles == now.blocking_cycles;
            if (ok && steps[k].queue_depth == 1) ok = now.blocking_cycles == steps[k].max_job_cycles + caps.job_overhead;
            if (ok && steps[k].queue_depth > 1) ok = now.blocking_cycles == steps[k].max_job_cycles * steps[k].queue_depth;
            snprintf(msg, sizeof msg, "step %u: rc %d, B %llu cycles, generation %u", k, rc, (unsigned long long)now.blocking_cycles, now.generation);
            report("knob-step-applied-and-published", ok, msg);
            report("job-correct-after-step", run_relu(fd, &in, &out, &ok) == QCEL_E_OK && ok, "");
            cur = now;
        }
    }
    /* out of range is refused, in force is unchanged */
    cfg = cur.cfg; cfg.clk_div = 9;
    report("out-of-range-refused", qcel_config_set(fd, &cfg, &now) == EINVAL && qcel_config_get(fd, &now) == 0 && !memcmp(&now.cfg, &cur.cfg, sizeof cfg), "");
    cfg = cur.cfg; cfg.queue_depth = 5;
    report("above-manifest-ceiling-refused", qcel_config_set(fd, &cfg, &now) == EINVAL, "");

    /* a profile may only tighten: the mode's job size and batch window are the ceiling admission counted on */
    {
        qcel_profile_t pr;
        memset(&pr, 0, sizeof pr); strcpy(pr.type, "tight_t");
        pr.present_mask = QCEL_PROF_MAX_JOB; pr.max_job_cycles = cur.cfg.max_job_cycles + 1;
        report("profile-above-the-mode-job-size-refused", qcel_profile_set(fd, &pr) == EINVAL, "");
        pr.present_mask = QCEL_PROF_BATCH; pr.max_job_cycles = 0; pr.batch_window_ns = cur.cfg.batch_window_ns + 1;
        report("profile-above-the-mode-batch-window-refused", qcel_profile_set(fd, &pr) == EINVAL, "");
        pr.present_mask = QCEL_PROF_MAX_JOB | QCEL_PROF_BATCH; pr.max_job_cycles = cur.cfg.max_job_cycles; pr.batch_window_ns = cur.cfg.batch_window_ns;
        report("profile-equal-to-the-mode-accepted", qcel_profile_set(fd, &pr) == 0, "");
        pr.present_mask = QCEL_PROF_MAX_JOB; pr.max_job_cycles = cur.cfg.max_job_cycles / 2;
        report("profile-below-the-mode-accepted", qcel_profile_set(fd, &pr) == 0, "");
        report("profiles-cleared", qcel_profile_clear(fd) == 0, "");
    }

    /* restore the wide configuration for the rest */
    cfg = cur.cfg; cfg.queue_depth = 4; cfg.max_job_cycles = 2000000; cfg.clk_div = 1;
    report("restore", qcel_config_set(fd, &cfg, &cur) == 0, "");

    /* a change requested with work queued and in flight: nothing fails, nothing is reset */
    {
        qcel_stats_t b4, af;
        qcel_submit_t r[16];
        qcel_wait_t w;
        unsigned i, bad = 0;
        qcel_stats(fd, &b4);
        for (i = 0; i < 16; i++) {
            relu_req(&r[i], &in, &out, 64);
            r[i].in.off = r[i].out.off = (uint64_t)i * 64;
            memset(in.mem + i * 64, 0x11, 64);
            if (qcel_submit(fd, &r[i])) { printf("M8 setup: submit\n"); return 2; }
        }
        cfg = cur.cfg; cfg.queue_depth = 2;
        rc = qcel_config_set(fd, &cfg, &now);
        for (i = 0; i < 16; i++) if (wait_bounded(fd, r[i].job_id, &w) || w.status != QCEL_E_OK) bad++;
        qcel_stats(fd, &af);
        snprintf(msg, sizeof msg, "set rc %d, %u of 16 jobs not OK", rc, bad);
        report("change-with-jobs-in-flight", rc == 0 && bad == 0 && af.faults == b4.faults && af.resets == b4.resets, msg);
        cur = now;
    }

    /* lowering the size cap drops queued jobs that no longer fit, with their own status. The jobs are held in a long batch
       window so they are still queued when the cap changes, whatever the speed of the device. */
    {
        struct qbuf gi, gw, go;
        qcel_submit_t r[24];
        qcel_wait_t w;
        unsigned i, shed = 0, ran = 0;
        if (qbuf_new(fd, &gi, 65536) || qbuf_new(fd, &gw, 65536) || qbuf_new(fd, &go, 65536)) return 2;
        cfg = cur.cfg; cfg.batch_window_ns = 300000000ull;
        if (qcel_config_set(fd, &cfg, &now)) { printf("M8 setup: cannot set the batch window\n"); return 2; }
        for (i = 0; i < 24; i++) {
            memset(&r[i], 0, sizeof r[i]);
            r[i].op = QCEL_OP_GEMM_INT8;
            r[i].in.buf_id = gi.id; r[i].in.len = 65536; r[i].wt.buf_id = gw.id; r[i].wt.len = 65536; r[i].out.buf_id = go.id; r[i].out.len = 65536;
            r[i].dims[0] = r[i].dims[1] = r[i].dims[2] = 256;
            if (qcel_submit(fd, &r[i])) { printf("M8 setup: gemm submit\n"); return 2; }
        }
        cfg.max_job_cycles = 100000; /* the window is kept, so nothing has been fed to the device yet */
        rc = qcel_config_set(fd, &cfg, &now);
        for (i = 0; i < 24; i++) {
            if (wait_bounded(fd, r[i].job_id, &w)) { shed = 9999; break; }
            if (w.status == QCEL_E_SHED) shed++; else if (w.status == QCEL_E_OK) ran++;
        }
        snprintf(msg, sizeof msg, "%u dropped with QCEL_E_SHED, %u ran", shed, ran);
        report("lower-cap-drops-queued-oversize-jobs", rc == 0 && shed == 24 && ran == 0, msg);
        rc = qcel_config_set(fd, &cur.cfg, &now);
        report("cap-restored", rc == 0, "");
    }

    /* the batch window holds a job (state, not time) */
    {
        qcel_submit_t r;
        qcel_wait_t w;
        uint32_t st = 99;
        cfg = cur.cfg; cfg.batch_window_ns = 300000000ull; /* long enough that the poll below cannot lose the race */
        report("batch-window-set", qcel_config_set(fd, &cfg, &now) == 0, "");
        relu_req(&r, &in, &out, 64);
        ok = qcel_submit(fd, &r) == 0 && qcel_poll(fd, r.job_id, &st) == 0;
        report("job-held-inside-window", ok && st == QCEL_JOB_QUEUED, "");
        report("held-job-then-completes", wait_bounded(fd, r.job_id, &w) == 0 && w.status == QCEL_E_OK, "");
        report("batch-window-cleared", qcel_config_set(fd, &cur.cfg, &now) == 0, "");
    }

    /* contracts and admission */
    {
        qcel_contract_t c1, hopeless, c3;
        qcel_admit_t ad;
        cfg = cur.cfg;
        memset(&c1, 0, sizeof c1); strcpy(c1.name, "ctl-loop"); c1.period_ns = c1.deadline_ns = 10000000ull; c1.wcet_cycles = 2000;
        rc = qcel_contract(fd, &c1);
        report("contract-registered", rc == 0 && c1.result == 0 && c1.contract_id != 0, "");
        {   /* the name is written into the admission log that qcel-casefile parses: nothing but [A-Za-z0-9_.-] */
            static const char *const bad[] = { "a b", "a\"b", "a=b", "a\nb", "a,b", "ctl loop", "\x01" };
            unsigned k, refused = 0;
            qcel_contract_t t;
            for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
                memset(&t, 0, sizeof t); strcpy(t.name, bad[k]); t.period_ns = t.deadline_ns = 10000000ull; t.wcet_cycles = 2000;
                if (qcel_contract(fd, &t) == EINVAL) refused++;
            }
            snprintf(msg, sizeof msg, "%u of %u refused", refused, (unsigned)(sizeof bad / sizeof bad[0]));
            report("contract-names-outside-the-safe-set-refused", refused == sizeof bad / sizeof bad[0], msg);
            memset(&t, 0, sizeof t); strcpy(t.name, "A_b-c.9"); t.period_ns = t.deadline_ns = 10000000ull; t.wcet_cycles = 2000;
            rc = qcel_contract(fd, &t);
            report("contract-name-in-the-safe-set-accepted", rc == 0 && t.result == 0, "");
            t.flags = 1; (void)qcel_contract(fd, &t);
            memset(&t, 0, sizeof t); strcpy(t.name, "huge"); t.period_ns = t.deadline_ns = 3601ull * 1000000000ull; t.wcet_cycles = 2000;
            report("absurd-period-refused", qcel_contract(fd, &t) == EINVAL, "");
        }
        memset(&hopeless, 0, sizeof hopeless); strcpy(hopeless.name, "too-tight"); hopeless.period_ns = hopeless.deadline_ns = 1000000ull; hopeless.wcet_cycles = 1000;
        rc = qcel_contract(fd, &hopeless);
        snprintf(msg, sizeof msg, "%.100s", hopeless.why);
        report("impossible-contract-refused-naming-it", rc == 0 && hopeless.result == EBUSY && strstr(hopeless.why, "too-tight") != NULL, msg);
        cfg.queue_depth = 4; cfg.batch_window_ns = 5000000ull; /* 5 ms on top of 8 ms blocking: the 10 ms contract would miss */
        rc = qcel_admit(fd, &cfg, &ad);
        snprintf(msg, sizeof msg, "%.100s", ad.why);
        report("admit-refuses-and-names-contract", rc == 0 && ad.result == EBUSY && ad.contract == 0 && strstr(ad.why, "ctl-loop") != NULL, msg);
        cfg = cur.cfg; cfg.queue_depth = 1; cfg.max_job_cycles = 1000000;
        report("admit-accepts-safe-config", qcel_admit(fd, &cfg, &ad) == 0 && ad.result == 0, "");
        cfg = cur.cfg; cfg.queue_depth = 4; cfg.batch_window_ns = 5000000ull;
        c1.flags = 1;
        report("contract-dropped", qcel_contract(fd, &c1) == 0, "");
        report("admit-passes-without-the-contract", qcel_admit(fd, &cfg, &ad) == 0 && ad.result == 0, "");

        /* a contract dies with its client */
        cfg = cur.cfg; cfg.queue_depth = 1; cfg.max_job_cycles = 500000;
        report("narrow-config-for-contract-test", qcel_config_set(fd, &cfg, &now) == 0, "");
        memset(&c3, 0, sizeof c3); strcpy(c3.name, "perception"); c3.period_ns = c3.deadline_ns = 4000000ull; c3.wcet_cycles = 100000;
        report("contract-on-second-client", qcel_contract(fd2, &c3) == 0 && c3.result == 0, "");
        cfg.batch_window_ns = 3900000ull;
        rc = qcel_admit(fd, &cfg, &ad);
        report("admit-names-the-second-clients-contract", rc == 0 && ad.result == EBUSY && strstr(ad.why, "perception") != NULL, "");
        close(fd2);
        fd2 = -1;
        rc = qcel_admit(fd, &cfg, &ad);
        report("contract-gone-when-client-closes", rc == 0 && ad.result == 0, "");
        report("config-restored", qcel_config_set(fd, &cur.cfg, &now) == 0, "");
    }

    /* shedding: best-effort queued work goes, a contract holder's stays */
    {
        qcel_contract_t hold;
        qcel_submit_t be[8], ho[4];
        qcel_wait_t w;
        struct qbuf bin, bout;
        unsigned i, dropped = 0, kept_ok = 0;
        uint32_t count = 0;
        int fd3;
        if (qcel_open("/dev/qcel/0", &fd3) || qbuf_new(fd3, &bin, 4096) || qbuf_new(fd3, &bout, 4096)) return 2;
        memset(&hold, 0, sizeof hold); strcpy(hold.name, "holder"); hold.period_ns = hold.deadline_ns = 10000000ull; hold.wcet_cycles = 2000;
        report("holder-contract", qcel_contract(fd, &hold) == 0 && hold.result == 0, "");
        cfg = cur.cfg; cfg.batch_window_ns = 300000000ull; /* hold everything queued so there is something to shed */
        /* the holder's window must still admit its contract: 8 ms + 0.3 s misses, so use the controller to force it:
           a forced change is applied regardless of admission */
        report("forced-batch-window", qcel_config_set(fd, &cfg, &now) == 0, "");
        for (i = 0; i < 8; i++) { relu_req(&be[i], &bin, &bout, 64); be[i].in.off = be[i].out.off = i * 64u; if (qcel_submit(fd3, &be[i])) return 2; }
        for (i = 0; i < 4; i++) { relu_req(&ho[i], &in, &out, 64); ho[i].in.off = ho[i].out.off = i * 64u; if (qcel_submit(fd, &ho[i])) return 2; }
        rc = qcel_shed(fd, &count);
        snprintf(msg, sizeof msg, "count %u", count);
        report("shed-returns-the-best-effort-count", rc == 0 && count == 8, msg);
        for (i = 0; i < 8; i++) if (wait_bounded(fd3, be[i].job_id, &w) == 0 && w.status == QCEL_E_SHED) dropped++;
        for (i = 0; i < 4; i++) if (wait_bounded(fd, ho[i].job_id, &w) == 0 && w.status == QCEL_E_OK) kept_ok++;
        snprintf(msg, sizeof msg, "%u of 8 dropped, %u of 4 kept", dropped, kept_ok);
        report("shed-status-and-holder-untouched", dropped == 8 && kept_ok == 4, msg);
        hold.flags = 1;
        (void)qcel_contract(fd, &hold);
        report("config-restored-again", qcel_config_set(fd, &cur.cfg, &now) == 0, "");
        close(fd3);
    }

    /* a forced change that breaks a held contract is applied, logged, and raised as at-risk (once) */
    {
        qcel_contract_t hold;
        qcel_cfg wide;
        unsigned n;
        uint32_t r1;
        int chid2;
        memset(&hold, 0, sizeof hold); strcpy(hold.name, "forced-holder"); hold.period_ns = hold.deadline_ns = 10000000ull; hold.wcet_cycles = 2000;
        report("forced-holder-contract", qcel_contract(fd, &hold) == 0 && hold.result == 0, "");
        if (pulse_setup(fd, QCEL_SUB_AT_RISK, &chid2, &r1) || r1 != 0) { printf("M8 setup: subscribe\n"); return 2; }
        (void)drain_pulses(chid2, 100000000ull, 100000000ull);
        wide = cur.cfg; wide.batch_window_ns = 300000000ull;
        report("forced-change-applied", qcel_config_set(fd, &wide, &now) == 0 && now.cfg.batch_window_ns == wide.batch_window_ns, "");
        n = drain_pulses(chid2, 2000000000ull, 200000000ull);
        snprintf(msg, sizeof msg, "%u at-risk pulses", n);
        report("forced-change-breaking-a-contract-raises-at-risk", n == 1, msg);
        hold.flags = 1;
        (void)qcel_contract(fd, &hold);
        report("config-restored-after-forced", qcel_config_set(fd, &cur.cfg, &now) == 0, "");
    }

    /* subscriptions: one pulse per event */
    {
        qcel_cfg c2;
        unsigned n;
        uint32_t r1, r2;
        if (pulse_setup(fd, QCEL_SUB_AT_RISK, &chid, &r1) || r1 != 0) { printf("M8 setup: subscribe\n"); return 2; }
        {   struct sigevent ev;
            int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
            SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, _PULSE_CODE_MINAVAIL + 5, 0);
            MsgRegisterEvent(&ev, fd);
            r2 = (uint32_t)qcel_subscribe(fd, QCEL_SUB_CONFIG, &ev);
        }
        report("subscribed-to-config-changes", r2 == 0, "");
        report("at-risk-raised", qcel_at_risk(fd, "contract ctl-loop would miss") == 0, "");
        n = drain_pulses(chid, 2000000000ull, 200000000ull);
        report("at-risk-one-pulse", n == 1, "");
        c2 = cur.cfg; c2.clk_div = 2;
        rc = qcel_config_set(fd, &c2, &now);
        rc |= qcel_config_set(fd, &cur.cfg, &now);
        n = drain_pulses(chid, 2000000000ull, 200000000ull);
        snprintf(msg, sizeof msg, "%u pulses for 2 applied changes", n);
        report("config-change-one-pulse-each", rc == 0 && n == 2, msg);
    }

    /* profiles: stored and bounded (a match needs a security policy, which the secure-mode suite covers) */
    {
        qcel_profile_t p;
        unsigned i;
        int last = 0;
        memset(&p, 0, sizeof p);
        p.present_mask = QCEL_PROF_MAX_JOB; p.max_job_cycles = 1000;
        for (i = 0; i < 32; i++) { snprintf(p.type, sizeof p.type, "type_%u", i); last = qcel_profile_set(fd, &p); }
        report("thirty-two-profiles-accepted-like-a-signed-set", last == 0, "");
        snprintf(p.type, sizeof p.type, "type_32");
        report("thirty-third-profile-refused", qcel_profile_set(fd, &p) == ENOSPC, "");
        report("profiles-cleared", qcel_profile_clear(fd) == 0, "");
        strcpy(p.type, "type_x");
        report("profile-accepted-after-clear", qcel_profile_set(fd, &p) == 0, "");
        qcel_profile_clear(fd);
    }

    report("jobs-correct-at-the-end", run_relu(fd, &in, &out, &ok) == QCEL_E_OK && ok, "");
    {
        qcel_stats_t st;
        qcel_stats(fd, &st);
        report("no-device-fault-or-reset", st.faults == 0 && st.resets == 0, "");
    }
    printf("M8 result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
