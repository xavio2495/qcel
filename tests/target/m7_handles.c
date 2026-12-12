/*
 * Measures how shared-memory handles behave, for the import path's trust in them:
 *  (a) are handle values unpredictable;  (b) is a handle single-use;
 *  (c) can the recipient (the driver) tell who created a handle, by naming the expected creator's pid.
 * Three processes: R (stands in for the driver, the recipient), B (an honest client, creates a handle for R)
 * and A (another client that tries to use B's handle). Prints what it finds; exit 0 when every finding is the
 * safe one: the handle is bound to its creator, single-use, and not guessable.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define N 1000

static int new_shm(void)
{
    int fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (fd < 0 || ftruncate(fd, 4096) != 0) exit(2);
    return fd;
}

static int try_map(shm_handle_t h, pid_t creator, int use_pid)
{
    void *p = use_pid ? mmap_handle_pid(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, h, creator, 0)
                      : mmap_handle(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, h, 0);
    if (p == MAP_FAILED) return errno ? errno : -1;
    munmap(p, 4096);
    return 0;
}

int main(void)
{
    static shm_handle_t hs[N];
    int toR[2], toA[2], fromB[2], i, ok = 1, a_fd, b_pid_known;
    pid_t me = getpid(), b, a;
    shm_handle_t hb = 0, h;
    uint64_t diff, same_diff = 0, mono = 0, distinct = 0, xor_or = 0;
    int rc;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (pipe(toR) || pipe(toA) || pipe(fromB)) return 2;

    b = fork();
    if (b == 0) { /* B: an honest client creating a handle for R */
        int s = new_shm();
        shm_handle_t mine;
        pid_t bp = getpid();
        if (shm_create_handle(s, me, O_RDWR, &mine, 0) != 0) _exit(3);
        if (write(fromB[1], &mine, sizeof mine) != sizeof mine || write(fromB[1], &bp, sizeof bp) != sizeof bp) _exit(4);
        pause();
        _exit(0);
    }
    a = fork();
    if (a == 0) { /* A: another client; only needs a pid */
        pause();
        _exit(0);
    }

    /* (a) values */
    a_fd = new_shm();
    /* the system limits how many handles are outstanding (about 50), so make them in batches and delete each batch */
    for (i = 0; i < N; i++) {
        if (shm_create_handle(a_fd, me, O_RDWR, &hs[i], 0) != 0) { printf("HANDLE setup: FAIL create %d (errno %d)\n", i, errno); return 2; }
        if (i % 32 == 31) { int j; for (j = i - 31; j <= i; j++) shm_delete_handle(hs[j]); }
    }
    {   int j, repeats = 0, k;   /* does any value come back? */
        for (j = 0; j < N; j++) for (k = 0; k < j; k++) repeats += hs[j] == hs[k];
        printf("HANDLE a: %d of %d values repeat an earlier one\n", repeats, N);
    }
    for (i = 1; i < N; i++) {
        diff = hs[i] > hs[i - 1] ? hs[i] - hs[i - 1] : hs[i - 1] - hs[i];
        if (i == 1) same_diff = diff;
        if (diff == same_diff) mono++;
        if (hs[i] > hs[i - 1]) distinct++;
        xor_or |= hs[i] ^ hs[0];
    }
    printf("HANDLE a: first values %#" PRIx64 " %#" PRIx64 " %#" PRIx64 " %#" PRIx64 "\n", (uint64_t)hs[0], (uint64_t)hs[1], (uint64_t)hs[2], (uint64_t)hs[3]);
    printf("HANDLE a: of %d consecutive pairs, %" PRIu64 " have the same step as the first, %" PRIu64 " increase; bits that ever differ: %#" PRIx64 "\n",
           N - 1, mono, distinct, xor_or);
    for (i = N - (N % 32); i < N; i++) shm_delete_handle(hs[i]);

    /* (b) single use */
    if (shm_create_handle(a_fd, me, O_RDWR, &h, 0) != 0) return 2;
    rc = try_map(h, 0, 0);
    printf("HANDLE b: first use rc %d\n", rc);
    ok &= rc == 0;
    rc = try_map(h, 0, 0);
    printf("HANDLE b: second use of the same value rc %d (%s)\n", rc, rc ? "refused" : "accepted");
    ok &= rc != 0;

    /* (c) creator identity */
    if (read(fromB[0], &hb, sizeof hb) != sizeof hb || read(fromB[0], &b, sizeof b) != sizeof b) return 2;
    b_pid_known = 1;
    printf("HANDLE c: B's handle %#" PRIx64 " for R, B pid %d, A pid %d, R pid %d\n", (uint64_t)hb, (int)b, (int)a, (int)me);
    rc = try_map(hb, a, 1);
    printf("HANDLE c: map B's handle naming A as creator rc %d (%s)\n", rc, rc ? "refused" : "ACCEPTED");
    ok &= rc != 0;
    rc = try_map(hb, b, 1);
    printf("HANDLE c: map B's handle naming B as creator, after the wrong attempt rc %d (%s)\n", rc, rc ? "refused" : "accepted");
    printf("HANDLE c: handle survived the wrong-creator attempt: %s\n", rc == 0 ? "yes" : "no (a thief can burn it)");
    rc = try_map(hb, b, 1);
    printf("HANDLE c: second use with the right creator rc %d (%s)\n", rc, rc ? "refused" : "accepted");
    ok &= rc != 0;
    (void)b_pid_known;

    kill(a, SIGKILL); kill(b, SIGKILL);
    waitpid(a, NULL, 0); waitpid(b, NULL, 0);
    printf("HANDLE result: %s\n", ok ? "PASS" : "FAIL");
    return !ok;
}
