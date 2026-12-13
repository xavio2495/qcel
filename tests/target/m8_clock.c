/*
 * A step of the wall clock must not stall the queue. A job waits out a long batch window; while it waits the clock is set back
 * an hour, then restored. The job must still finish (waits are bounded only to detect a hang). Needs the controller role.
 */
#include <time.h>
#include "qtest.h"

int main(void)
{
    int fd, ok = 0;
    qcel_config_t cur, now;
    qcel_cfg cfg;
    struct qbuf in, out;
    qcel_submit_t r;
    qcel_wait_t w;
    struct timespec t0, back;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (qcel_open("/dev/qcel/0", &fd) || qbuf_new(fd, &in, 4096) || qbuf_new(fd, &out, 4096) || qcel_config_get(fd, &cur)) { printf("CLOCK setup: FAIL\n"); return 2; }
    cfg = cur.cfg; cfg.batch_window_ns = 2000000000ull;
    if (qcel_config_set(fd, &cfg, &now)) { printf("CLOCK setup: FAIL config\n"); return 2; }
    memset(&r, 0, sizeof r);
    r.op = QCEL_OP_RELU_INT8;
    r.in.buf_id = in.id; r.in.len = 64; r.out.buf_id = out.id; r.out.len = 64;
    if (qcel_submit(fd, &r)) { printf("CLOCK setup: FAIL submit\n"); return 2; }
    {   struct timespec nap = { 0, 200000000L };
        nanosleep(&nap, NULL);                       /* the dispatcher is now asleep until the batch window ends */
    }
    clock_gettime(CLOCK_REALTIME, &t0);
    back = t0; back.tv_sec -= 3600;
    if (clock_settime(CLOCK_REALTIME, &back)) { printf("CLOCK setup: FAIL clock_settime (%s)\n", strerror(errno)); return 2; }
    ok = wait_bounded(fd, r.job_id, &w) == 0 && w.status == QCEL_E_OK;
    {   struct timespec fwd;
        clock_gettime(CLOCK_REALTIME, &fwd);
        fwd.tv_sec += 3600;
        (void)clock_settime(CLOCK_REALTIME, &fwd);
    }
    (void)qcel_config_set(fd, &cur.cfg, &now);
    printf("CLOCK job-finishes-after-the-wall-clock-steps-back: %s\n", ok ? "PASS" : "FAIL");
    return !ok;
}
