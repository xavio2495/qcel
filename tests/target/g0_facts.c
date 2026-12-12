/*
 * G0 facts for Stage C, measured on target.
 *   g0_facts k3-server            receives one message, prints the sender's security type name
 *   g0_facts k3-client <pid>      sends one message to the k3-server with that pid
 *   g0_facts target               runs (sleeping) so a daemon can change it; prints its pid first
 *   g0_facts k4 <pid>             from another process: set the target's priority, runmask and a
 *                                 sporadic budget, read each back, report applied / not applied
 * Every line is "G0 <fact>: <value>"; the program exits non-zero only on a harness error.
 */
#include <errno.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/syspage.h>
#include <time.h>
#include <unistd.h>
#include <secpol/secpol.h>

static int parse_pid(const char *s, pid_t *p)
{
    char *end;
    long v;
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno || end == s || *end || v <= 0 || v > 0x7fffffff) return 0;
    *p = (pid_t)v;
    return 1;
}

static int k3_server(void)
{
    int chid = ChannelCreate(0), rcvid;
    struct _msg_info info;
    struct _client_info ci;
    unsigned type_id = 0;
    char buf[16];
    secpol_file_t *pol;
    const char *name = NULL;

    if (chid == -1) return 2;
    printf("G0 k3-server: pid %d chid %d\n", getpid(), chid);
    fflush(stdout);
    rcvid = MsgReceive(chid, buf, sizeof buf, &info);
    if (rcvid <= 0) { printf("G0 k3-receive: failed %s\n", strerror(errno)); return 2; }
    {   /* the receive itself reports the sender's type */
        secpol_file_t *p0 = secpol_open(NULL, 0);
        const char *n0 = p0 ? secpol_get_type_name(p0, info.type_id) : NULL;
        printf("G0 k3-msginfo-type: %u (%s)\n", info.type_id, n0 ? n0 : "?");
        if (p0) secpol_close(p0);
    }
    if (ConnectClientInfoExtraArgs(info.scoid, &ci, 0, NULL, 0, &type_id) == -1) {
        printf("G0 k3-client-info: failed %s\n", strerror(errno));
    } else {
        printf("G0 k3-type-id: %u (client pid %d uid %d)\n", type_id, ci.pid, (int)ci.cred.euid);
        pol = secpol_open(NULL, 0);
        if (pol) name = secpol_get_type_name(pol, type_id);
        printf("G0 k3-type-name: %s\n", name ? name : (pol ? "(no name for id)" : "(no policy loaded)"));
        if (pol) secpol_close(pol);
    }
    MsgReply(rcvid, 0, NULL, 0);
    return 0;
}

static int k3_client(pid_t server)
{
    int coid = ConnectAttach(0, server, 1, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) { printf("G0 k3-connect: failed %s\n", strerror(errno)); return 2; }
    if (MsgSend(coid, "hi", 3, NULL, 0) == -1) { printf("G0 k3-send: failed %s\n", strerror(errno)); return 2; }
    {
        secpol_file_t *pol = secpol_open(NULL, 0);
        uint32_t me = secpol_type_id();
        const char *nm = pol ? secpol_get_type_name(pol, me) : NULL;
        printf("G0 k3-client: sent as pid %d, own type id %u (%s)\n", getpid(), me, nm ? nm : "?");
        if (pol) secpol_close(pol);
    }
    return 0;
}

static int target(void)
{
    printf("G0 target: pid %d\n", getpid());
    fflush(stdout);
    for (;;) sleep(1);
    return 0;
}

static int k4(pid_t pid)
{
    struct sched_param sp;
    int pol, rc;
    unsigned ncpu = _syspage_ptr->num_cpu;

    /* priority: SchedSet on another process's thread 1, read back with SchedGet */
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = 15;
    rc = SchedSet(pid, 1, SCHED_RR, &sp);
    if (rc == -1) printf("G0 k4-priority: not applied %s\n", strerror(errno));
    else {
        memset(&sp, 0, sizeof sp);
        pol = SchedGet(pid, 1, &sp);
        printf("G0 k4-priority: %s (policy %d prio %d)\n", pol == SCHED_RR && sp.sched_priority == 15 ? "applied" : "mismatch", pol, sp.sched_priority);
    }

    /* sporadic budget: SCHED_SPORADIC with a replenishment period and budget */
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = 14;
    sp.sched_ss_low_priority = 8;
    sp.sched_ss_max_repl = 4;
    sp.sched_ss_repl_period.tv_nsec = 100000000;
    sp.sched_ss_init_budget.tv_nsec = 20000000;
    rc = SchedSet(pid, 1, SCHED_SPORADIC, &sp);
    if (rc == -1) printf("G0 k4-sporadic: not applied %s\n", strerror(errno));
    else {
        memset(&sp, 0, sizeof sp);
        pol = SchedGet(pid, 1, &sp);
        printf("G0 k4-sporadic: %s (policy %d low %d)\n", pol == SCHED_SPORADIC ? "applied" : "mismatch", pol, sp.sched_ss_low_priority);
    }

    /* runmask: ThreadCtlExt on another process's thread 1, pinning it to CPU 0 */
    if (ncpu < 2) {
        printf("G0 k4-runmask: skipped (one CPU)\n");
    } else {
        unsigned mask = 1u;
        rc = ThreadCtlExt(pid, 1, _NTO_TCTL_RUNMASK, (void *)(uintptr_t)mask);
        printf("G0 k4-runmask: %s\n", rc == -1 ? strerror(errno) : "applied");
    }
    return 0;
}

int main(int argc, char **argv)
{
    pid_t p;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc == 2 && !strcmp(argv[1], "k3-server")) return k3_server();
    if (argc == 3 && !strcmp(argv[1], "k3-client") && parse_pid(argv[2], &p)) return k3_client(p);
    if (argc == 2 && !strcmp(argv[1], "target")) return target();
    if (argc == 3 && !strcmp(argv[1], "k4") && parse_pid(argv[2], &p)) return k4(p);
    fprintf(stderr, "usage: g0_facts k3-server | k3-client PID | target | k4 PID\n");
    return 2;
}
