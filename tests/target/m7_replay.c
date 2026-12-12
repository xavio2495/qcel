/*
 * A client must not be able to import another client's buffer by replaying or guessing its shared-memory
 * handle. B creates a handle for the driver and has not used it yet; A (another process) sends IMPORT with
 * B's handle value, and with guesses around its own handles. All must be refused, and B's import must
 * still work afterwards (the failed attempts did not use the handle up).
 */
#include "qtest.h"
#include <sys/wait.h>

static int failures;

static void report(const char *name, int ok, const char *detail)
{
    printf("REPLAY %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

static int import_raw(int fd, shm_handle_t h, uint64_t size, uint32_t *id)
{
    qcel_import_t m;
    int rc;
    memset(&m, 0, sizeof m);
    m.hdr.abi_major = QCEL_ABI_MAJOR; m.hdr.abi_minor = QCEL_ABI_MINOR; m.hdr.size = sizeof m;
    m.shm_handle = h; m.size = size;
    rc = devctl(fd, DCMD_QCEL_IMPORT, &m, sizeof m, NULL);
    if (rc == 0) *id = m.buf_id;
    return rc;
}

int main(void)
{
    int fd, to_a[2], to_b[2], rc, i, accepted = 0, status;
    qcel_version_t v;
    pid_t b;
    shm_handle_t hb = 0, mine, g;
    uint32_t id;
    int s;
    char msg[96], tok = 'G';

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (pipe(to_a) || pipe(to_b) || qcel_open("/dev/qcel/0", &fd) || qcel_version(fd, &v)) { printf("REPLAY setup: FAIL\n"); return 2; }
    b = fork();
    if (b == 0) { /* B: creates a handle for the driver, waits, then imports it itself */
        int bfd, bs = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600), r;
        shm_handle_t h;
        uint32_t bid;
        if (bs < 0 || ftruncate(bs, 4096) || qcel_open("/dev/qcel/0", &bfd)) _exit(3);
        if (shm_create_handle(bs, (pid_t)v.server_pid, O_RDWR, &h, 0) != 0) _exit(4);
        if (write(to_a[1], &h, sizeof h) != sizeof h || read(to_b[0], &tok, 1) != 1) _exit(5);
        r = import_raw(bfd, h, 4096, &bid);
        _exit(r == 0 ? 0 : 6);
    }
    if (read(to_a[0], &hb, sizeof hb) != sizeof hb) return 2;

    rc = import_raw(fd, hb, 4096, &id);
    snprintf(msg, sizeof msg, "rc %d (%s)", rc, strerror(rc));
    report("replayed-handle-refused", rc != 0, msg);
    report("replayed-handle-is-EPERM", rc == EPERM, "");

    s = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (s < 0 || ftruncate(s, 4096) || shm_create_handle(s, (pid_t)v.server_pid, O_RDWR, &mine, 0)) return 2;
    for (i = -20; i <= 20; i++) { /* handle values are consecutive small integers: guess around them */
        g = mine + (shm_handle_t)i;
        if (g == mine || g == 0) continue;
        if (import_raw(fd, g, 4096, &id) == 0) accepted++;
    }
    report("guessed-neighbours-refused", accepted == 0, accepted ? "a guessed handle was accepted" : "40 guesses, none accepted");
    rc = import_raw(fd, mine, 4096, &id);
    report("own-handle-still-works", rc == 0, "");

    if (write(to_b[1], &tok, 1) != 1) return 2;
    if (waitpid(b, &status, 0) < 0) return 2;
    report("owner-import-unaffected-by-the-attempts", WIFEXITED(status) && WEXITSTATUS(status) == 0, "");
    printf("REPLAY result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
