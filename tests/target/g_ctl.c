/*
 * Controller-side helper for the qcel-modes end-to-end checks against the real server:
 *   g_ctl config                        print the configuration in force
 *   g_ctl admit CLK DEPTH JOB BATCH     ask the server whether a configuration keeps every contract
 *   g_ctl contract NAME PERIOD DEADLINE WCET   register a contract and hold it until SIGTERM (times in ns, wcet in cycles)
 *   g_ctl heat                          run large jobs until the device reports hot (bounded)
 *   g_ctl hot                           print whether the device is hot now
 * The server must have been started with a manifest whose controller is this uid (m8_modes.manifest: uid 0).
 */
#include "qtest.h"
#include <signal.h>

static volatile sig_atomic_t stop;
static void on_term(int s) { (void)s; stop = 1; }

static unsigned long long num(const char *s) { return strtoull(s, NULL, 10); }

int main(int argc, char **argv)
{
    int fd;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2 || qcel_open("/dev/qcel/0", &fd)) { fprintf(stderr, "usage: g_ctl config|admit|contract|heat|hot ...\n"); return 2; }

    if (!strcmp(argv[1], "config")) {
        qcel_config_t c;
        if (qcel_config_get(fd, &c)) return 1;
        printf("clk_div=%u queue_depth=%u max_job_cycles=%llu batch_window=%llu generation=%u\n", c.cfg.clk_div, c.cfg.queue_depth,
               (unsigned long long)c.cfg.max_job_cycles, (unsigned long long)c.cfg.batch_window_ns, c.generation);
        return 0;
    }
    if (!strcmp(argv[1], "admit") && argc == 6) {
        qcel_cfg cfg = { (uint32_t)num(argv[2]), (uint32_t)num(argv[3]), num(argv[4]), num(argv[5]) };
        qcel_admit_t a;
        memset(&a, 0, sizeof a);
        if (qcel_admit(fd, &cfg, &a)) return 1;
        printf("result=%d contract=%d why=%s\n", a.result, a.contract, a.why);
        return a.result == 0 ? 0 : 3;
    }
    if (!strcmp(argv[1], "contract") && argc == 6) {
        qcel_contract_t c;
        memset(&c, 0, sizeof c);
        snprintf(c.name, sizeof c.name, "%s", argv[2]);
        c.period_ns = num(argv[3]); c.deadline_ns = num(argv[4]); c.wcet_cycles = num(argv[5]);
        if (qcel_contract(fd, &c)) return 1;
        printf("contract %s: result=%d id=%u %s\n", c.name, c.result, c.contract_id, c.why);
        if (c.result != 0) return 3;
        signal(SIGTERM, on_term);
        while (!stop) pause();                                       /* the contract lives as long as this client */
        return 0;
    }
    if (!strcmp(argv[1], "hot")) {
        qcel_thermal_t t;
        if (qcel_thermal_get(fd, &t) || !t.available) return 1;
        printf("hot=%u temp_mc=%u\n", t.hot, t.temp_mc);
        return t.hot ? 0 : 3;
    }
    if (!strcmp(argv[1], "heat")) {
        struct qbuf gi, gw, go;
        qcel_submit_t r[8];
        uint64_t ids[8];
        unsigned sent = 0, k;
        qcel_thermal_t t;
        if (qbuf_new(fd, &gi, 65536) || qbuf_new(fd, &gw, 65536) || qbuf_new(fd, &go, 65536)) return 1;
        while (sent < 40000) {                                       /* bounded: a model with no thermal part ends here */
            k = sent % 8;
            if (sent >= 8) { qcel_wait_t w; if (wait_bounded(fd, ids[k], &w)) return 1; }
            memset(&r[k], 0, sizeof r[k]);
            r[k].op = QCEL_OP_GEMM_INT8;
            r[k].in.buf_id = gi.id; r[k].in.len = 65536; r[k].wt.buf_id = gw.id; r[k].wt.len = 65536; r[k].out.buf_id = go.id; r[k].out.len = 65536;
            r[k].dims[0] = r[k].dims[1] = r[k].dims[2] = 256;
            if (qcel_submit(fd, &r[k])) return 1;
            ids[k] = r[k].job_id;
            sent++;
            if ((sent & 15) == 0 && qcel_thermal_get(fd, &t) == 0 && t.hot) { printf("hot after %u jobs, temp_mc=%u\n", sent, t.temp_mc); return 0; }
        }
        printf("never hot after %u jobs\n", sent);
        return 3;
    }
    return 2;
}
