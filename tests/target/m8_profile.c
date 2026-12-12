/*
 * One 256^3 GEMM job (about 262,400 cycles at clock divider 1) submitted by whatever security type this
 * process runs as. With a profile pushed for that type whose max_job_cycles is lower, the submit must be
 * refused as too big; an untyped client (or a type without a profile) is accepted.
 *   m8_profile check e2big|ok      exit 0 only if the result is the expected one
 *   m8_profile push <type> <cycles>  (controller) push a profile for <type> with that cap
 *   m8_profile clear                 (controller) drop all profiles
 */
#include "qtest.h"

int main(int argc, char **argv)
{
    int fd, rc;
    unsigned long long cap;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2 || qcel_open("/dev/qcel/0", &fd)) { fprintf(stderr, "usage: m8_profile check e2big|ok | push <type> <cycles> | clear\n"); return 2; }
    if (!strcmp(argv[1], "clear") && argc == 2) {
        rc = qcel_profile_clear(fd);
        printf("PROFILE clear: rc %d\n", rc);
        return rc != 0;
    }
    if (!strcmp(argv[1], "push") && argc == 4) {
        qcel_profile_t p;
        if (strlen(argv[2]) >= sizeof p.type || qnum(argv[3], 1, 100000000ull, &cap)) { fprintf(stderr, "m8_profile: bad type or cycles\n"); return 2; }
        memset(&p, 0, sizeof p);
        strcpy(p.type, argv[2]);
        p.present_mask = QCEL_PROF_MAX_JOB; p.max_job_cycles = cap;
        rc = qcel_profile_set(fd, &p);
        printf("PROFILE push %s %llu: rc %d (%s)\n", argv[2], cap, rc, strerror(rc));
        return rc != 0;
    }
    if (!strcmp(argv[1], "check") && argc == 3 && (!strcmp(argv[2], "e2big") || !strcmp(argv[2], "ok"))) {
        struct qbuf gi, gw, go;
        qcel_submit_t r;
        qcel_wait_t w;
        int want_big = !strcmp(argv[2], "e2big"), got_big, good;
        int e = qbuf_new(fd, &gi, 65536);
        if (!e) e = qbuf_new(fd, &gw, 65536);
        if (!e) e = qbuf_new(fd, &go, 65536);
        if (e) { printf("PROFILE setup: FAIL (%s)\n", strerror(e)); return 2; }
        memset(&r, 0, sizeof r);
        r.op = QCEL_OP_GEMM_INT8;
        r.in.buf_id = gi.id; r.in.len = 65536; r.wt.buf_id = gw.id; r.wt.len = 65536; r.out.buf_id = go.id; r.out.len = 65536;
        r.dims[0] = r.dims[1] = r.dims[2] = 256;
        rc = qcel_submit(fd, &r);
        got_big = rc == E2BIG;
        good = want_big ? got_big : (rc == 0 && wait_bounded(fd, r.job_id, &w) == 0 && w.status == QCEL_E_OK);
        printf("PROFILE job: rc %d (%s), expected %s: %s\n", rc, strerror(rc), argv[2], good ? "PASS" : "FAIL");
        return !good;
    }
    fprintf(stderr, "usage: m8_profile check e2big|ok | push <type> <cycles> | clear\n");
    return 2;
}
