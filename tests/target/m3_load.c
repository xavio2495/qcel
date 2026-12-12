/*
 * M3/M5 load client: m3_load <jobs> <priority> <outstanding> <wait|pulse> [tag]
 * Imports an input and an output buffer, then runs RELU jobs on them, keeping up to <outstanding> jobs
 * in flight. Every output is checked bit for bit. In "pulse" mode each completion must also arrive as
 * exactly one pulse. Prints one result line and exits 0 only if every check holds. A job's queueing
 * delay is measured in device cycles (never time) and compared with the published blocking term.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../../lib/libqcel.c"
#include "qnum.h"

#define LEN 256u
#define SLOTS 16u
#define PULSE_CODE (_PULSE_CODE_MINAVAIL + 3)
#define BOUND_NS 10000000000ull /* a job that takes longer than this is counted lost */

static int shared(uint64_t size, int8_t **mem)
{
    int fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (fd < 0 || ftruncate(fd, (off_t)size) != 0) return -1;
    *mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    return *mem == MAP_FAILED ? -1 : fd;
}

int main(int argc, char **argv)
{
    unsigned jobs, outstanding, submitted = 0, done = 0, wrong = 0, errs = 0, lost = 0, pulses = 0, over = 0, i;
    int prio, pulse, fd, chid = -1, coid, in_fd, out_fd, rc;
    uint64_t ids[SLOTS], max_extra = 0;
    uint32_t in_id, out_id;
    int8_t *in, *out;
    qcel_caps_t caps;
    const char *tag;

    {
        unsigned long long a, b, c;
        if (argc < 5 || argc > 6 || qnum(argv[1], 1, 100000000ull, &a) || qnum(argv[2], 1, 255, &b) || qnum(argv[3], 1, SLOTS, &c) ||
            (strcmp(argv[4], "pulse") && strcmp(argv[4], "wait"))) {
            fprintf(stderr, "usage: m3_load <jobs >=1> <priority 1..255> <outstanding 1..%u> <wait|pulse> [tag]\n", SLOTS);
            return 2;
        }
        jobs = (unsigned)a; prio = (int)b; outstanding = (unsigned)c;
    }
    pulse = !strcmp(argv[4], "pulse"); tag = argc > 5 ? argv[5] : argv[2];
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (pthread_setschedprio(pthread_self(), prio) != 0) { printf("M3 load %s: FAIL setprio\n", tag); return 1; }

    in_fd = shared(4096, &in); out_fd = shared(4096, &out);
    if (in_fd < 0 || out_fd < 0) return 2;
    if ((rc = qcel_open("/dev/qcel/0", &fd)) || (rc = qcel_caps(fd, &caps)) ||
        (rc = qcel_import(fd, in_fd, 4096, &in_id)) || (rc = qcel_import(fd, out_fd, 4096, &out_id))) {
        printf("M3 load %s: FAIL setup rc %d\n", tag, rc);
        return 1;
    }
    if (pulse) {
        struct sigevent ev;
        chid = ChannelCreate(_NTO_CHF_PRIVATE);
        coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
        SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_CODE, 0);
        if (chid == -1 || coid == -1) { printf("M3 load %s: FAIL channel (%d)\n", tag, errno); return 1; }
        if (MsgRegisterEvent(&ev, fd) == -1) { printf("M3 load %s: FAIL MsgRegisterEvent (%d)\n", tag, errno); return 1; }
        if ((rc = qcel_set_event(fd, &ev))) { printf("M3 load %s: FAIL set_event rc %d\n", tag, rc); return 1; }
    }

    while (done + lost < jobs) {
        /* fill the pipeline, each job on its own slot of the buffers */
        while (submitted < jobs && submitted - done - lost < outstanding) {
            unsigned slot = submitted % SLOTS;
            qcel_submit_t r;
            for (i = 0; i < LEN; i++) in[slot * LEN + i] = (int8_t)((submitted * 31u + i * 7u) & 0xff);
            memset(&out[slot * LEN], 0x55, LEN);
            memset(&r, 0, sizeof r);
            r.op = QCEL_OP_RELU_INT8;
            r.in.buf_id = in_id;   r.in.off = slot * LEN;  r.in.len = LEN;
            r.out.buf_id = out_id; r.out.off = slot * LEN; r.out.len = LEN;
            if ((rc = qcel_submit(fd, &r))) { printf("M3 load %s: FAIL submit rc %d at job %u\n", tag, rc, submitted); return 1; }
            ids[slot] = r.job_id;
            submitted++;
        }
        {   /* reap the oldest outstanding job */
            unsigned n = done + lost, slot = n % SLOTS;
            qcel_wait_t w;
            uint64_t ns = BOUND_NS;
            if (pulse) { /* a pulse per completion arrives before the wait is needed */
                struct _pulse p;
                TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &ns, NULL);
                if (MsgReceivePulse(chid, &p, sizeof p, NULL) == 0 && p.code == PULSE_CODE) pulses++;
                ns = BOUND_NS;
            }
            TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_REPLY, NULL, &ns, NULL);
            rc = qcel_wait(fd, ids[slot], &w);
            if (rc) { lost++; continue; }
            for (i = 0; i < LEN; i++) {
                int8_t v = in[slot * LEN + i];
                if (out[slot * LEN + i] != (v > 0 ? v : 0)) { wrong++; break; }
            }
            if (w.status != QCEL_E_OK) errs++;
            if (w.wait_cycles > caps.blocking_cycles + w.cycles) over++;
            if (w.wait_cycles > w.cycles && w.wait_cycles - w.cycles > max_extra) max_extra = w.wait_cycles - w.cycles;
            done++;
        }
    }
    if (pulse) { /* no stray extra pulse */
        struct _pulse p;
        uint64_t ns = 200000000ull;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &ns, NULL);
        if (MsgReceivePulse(chid, &p, sizeof p, NULL) == 0) pulses++;
    }
    i = !wrong && !errs && !lost && !over && done == jobs && (!pulse || pulses == jobs);
    printf("M3 load %s: %s prio %d jobs %u done %u wrong %u errs %u lost %u pulses %u over_bound %u max_wait_beyond_own %" PRIu64 " bound %" PRIu64 "\n",
           tag, i ? "PASS" : "FAIL", prio, jobs, done, wrong, errs, lost, pulses, over, max_extra, caps.blocking_cycles);
    return !i;
}
