#include "../../modes/ctl.h"
#include <stdlib.h>
#include <string.h>

/* Two bytes per input: what it is, and a value. Whatever the order, the controller stays consistent: the mode in force
   exists, the configuration the server holds is that mode's, and the switch count matches. */
static int f_admit(void *ctx, const qcel_ctl_cfg *cfg, char *why, size_t cap)
{
    (void)ctx;
    if (cfg->max_job_cycles > 1500000) { strncpy(why, "contract fuzz would miss", cap - 1); why[cap - 1] = 0; return 1; }
    return 0;
}
static int f_apply(void *ctx, const qcel_ctl_cfg *cfg) { (void)ctx; return cfg->clk_div == 3 ? 5 : 0; }  /* some steps fail */
static int f_shed(void *ctx, unsigned *n) { (void)ctx; *n = 1; return 0; }
static void f_risk(void *ctx, const char *why) { (void)ctx; (void)why; }
static void f_log(void *ctx, int level, const char *msg) { (void)ctx; (void)level; (void)msg; }

static const char policy[] =
    "[mode.eco]\naccel.clk_div = 3\naccel.queue_depth = 1\naccel.max_job_cycles = 300_000\n"
    "[policy]\nthermal.enter = 70000\nthermal.exit = 60000\nthermal.mode = \"quiet\"\npower.battery = \"eco\"\n"
    "default = \"balanced\"\ndwell = 2\nrate.max = 3\nrate.window = 10\nmachine.carrying = \"deadline-first\"\n";

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static qcel_modefile mf;
    static const char *names[] = { "quiet", "balanced", "deadline-first", "max-throughput", "eco", "none", "Quiet" };
    static const char *states[] = { "carrying", "stopped", "Bad" };
    qcel_ctl c;
    qcel_ctl_ops ops = { NULL, f_admit, f_apply, f_shed, f_risk, f_log };
    unsigned line;
    uint64_t tick = 0;
    size_t i;
    qcel_ctl_cfg want;

    if (qcel_modes_load(policy, sizeof policy - 1, &mf, &line) != QCEL_MD_OK) abort();
    if (qcel_ctl_init(&c, &mf, &ops, 0) != 0) return 0;
    for (i = 0; i + 1 < size; i += 2) {
        uint8_t k = data[i] % 8, v = data[i + 1];
        tick += v % 3;
        switch (k) {
        case 0: (void)qcel_ctl_operator(&c, names[v % 7], tick); break;
        case 1: (void)qcel_ctl_machine(&c, states[v % 3], tick); break;
        case 2: qcel_ctl_power(&c, v & 1, tick); break;
        case 3: qcel_ctl_thermal(&c, (uint32_t)v * 1000u, tick); break;
        case 4: qcel_ctl_thermal_flag(&c, v & 1, tick); break;
        case 5: qcel_ctl_tick(&c, tick); break;
        case 6: qcel_ctl_thermal(&c, (uint32_t)v << 24, tick); break;
        default: qcel_ctl_tick(&c, tick - (tick > v ? v : tick)); break;   /* time going backwards */
        }
        qcel_cfg_of(&want, &mf.mode[c.cur]);
        if (c.cur >= mf.n_modes || c.seq != c.n_switch) abort();
        if (c.cfg.clk_div < 1 || c.cfg.clk_div > 8 || want.clk_div < 1) abort();   /* the believed configuration is always a real one */
        if (c.cfg.clk_div != want.clk_div || c.cfg.queue_depth != want.queue_depth || c.cfg.max_job_cycles != want.max_job_cycles ||
            c.cfg.batch_window != want.batch_window) abort();                       /* and it is the mode in force's, in all four fields */
    }
    return 0;
}
