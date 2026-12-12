/* Client library: thin, checked wrappers over the devctl set. Every call returns 0 or an errno value. */
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <unistd.h>
#include "include/qcel/qcel.h"

#define INIT(x) do { memset(&(x), 0, sizeof(x)); (x).hdr.abi_major = QCEL_ABI_MAJOR; \
    (x).hdr.abi_minor = QCEL_ABI_MINOR; (x).hdr.size = (uint32_t)sizeof(x); } while (0)

int qcel_version(int fd, qcel_version_t *out)
{
    return devctl(fd, DCMD_QCEL_VERSION, out, sizeof *out, NULL);
}

int qcel_open(const char *path, int *fd)
{
    qcel_version_t v;
    int f = open(path, O_RDWR), rc;
    if (f < 0) return errno;
    rc = qcel_version(f, &v);
    if (rc == 0 && v.hdr.abi_major != QCEL_ABI_MAJOR) rc = EPROTO;
    if (rc) { close(f); return rc; }
    *fd = f;
    return 0;
}

int qcel_reopen(int *fd, const char *path)
{
    int rc = EAGAIN, f, tries;
    if (!fd || !path) return EINVAL;
    if (*fd >= 0) { close(*fd); *fd = -1; }
    for (tries = 0; tries < 300; tries++) { /* the supervisor needs a moment to bring the driver back */
        struct timespec ts = { 0, 50 * 1000 * 1000 };
        rc = qcel_open(path, &f);
        if (rc == 0) { *fd = f; return 0; }
        nanosleep(&ts, NULL);
    }
    return rc;
}

int qcel_caps(int fd, qcel_caps_t *out)
{
    return devctl(fd, DCMD_QCEL_CAPS, out, sizeof *out, NULL);
}

int qcel_import(int fd, int shm_fd, uint64_t size, uint32_t *buf_id)
{
    qcel_version_t v;
    qcel_import_t m;
    shm_handle_t h;
    int rc = qcel_version(fd, &v);
    if (rc) return rc;
    if (shm_create_handle(shm_fd, (pid_t)v.server_pid, O_RDWR, &h, 0) != 0) return errno;
    INIT(m);
    m.shm_handle = h;
    m.size = size;
    rc = devctl(fd, DCMD_QCEL_IMPORT, &m, sizeof m, NULL);
    (void)shm_delete_handle(h); /* the server holds its own mapping now */
    if (rc == 0) *buf_id = m.buf_id;
    return rc;
}

int qcel_release(int fd, uint32_t buf_id)
{
    qcel_release_t m;
    INIT(m);
    m.buf_id = buf_id;
    return devctl(fd, DCMD_QCEL_RELEASE, &m, sizeof m, NULL);
}

int qcel_submit(int fd, qcel_submit_t *req)
{
    req->hdr.abi_major = QCEL_ABI_MAJOR; req->hdr.abi_minor = QCEL_ABI_MINOR; req->hdr.size = (uint32_t)sizeof *req;
    return devctl(fd, DCMD_QCEL_SUBMIT, req, sizeof *req, NULL);
}

int qcel_wait(int fd, uint64_t job_id, qcel_wait_t *out)
{
    INIT(*out);
    out->job_id = job_id;
    return devctl(fd, DCMD_QCEL_WAIT, out, sizeof *out, NULL);
}

int qcel_poll(int fd, uint64_t job_id, uint32_t *state)
{
    qcel_poll_t m;
    int rc;
    INIT(m);
    m.job_id = job_id;
    rc = devctl(fd, DCMD_QCEL_POLL, &m, sizeof m, NULL);
    if (rc == 0) *state = m.state;
    return rc;
}

int qcel_cancel(int fd, uint64_t job_id)
{
    qcel_cancel_t m;
    INIT(m);
    m.job_id = job_id;
    return devctl(fd, DCMD_QCEL_CANCEL, &m, sizeof m, NULL);
}

int qcel_set_event(int fd, const struct sigevent *ev)
{
    return devctl(fd, DCMD_QCEL_SET_EVENT, (void *)(uintptr_t)ev, sizeof *ev, NULL);
}

int qcel_config_get(int fd, qcel_config_t *out) { return devctl(fd, DCMD_QCEL_CONFIG_GET, out, sizeof *out, NULL); }

int qcel_config_set(int fd, const qcel_cfg *cfg, qcel_config_t *now)
{
    qcel_config_t m;
    int rc;
    INIT(m);
    m.cfg = *cfg;
    rc = devctl(fd, DCMD_QCEL_CONFIG_SET, &m, sizeof m, NULL);
    if (rc == 0 && now) *now = m;
    return rc;
}

int qcel_admit(int fd, const qcel_cfg *cfg, qcel_admit_t *out)
{
    INIT(*out);
    out->cfg = *cfg;
    return devctl(fd, DCMD_QCEL_ADMIT, out, sizeof *out, NULL);
}

int qcel_contract(int fd, qcel_contract_t *c)
{
    c->hdr.abi_major = QCEL_ABI_MAJOR; c->hdr.abi_minor = QCEL_ABI_MINOR; c->hdr.size = (uint32_t)sizeof *c;
    return devctl(fd, DCMD_QCEL_CONTRACT, c, sizeof *c, NULL);
}

int qcel_shed(int fd, uint32_t *count)
{
    qcel_shed_t m;
    int rc;
    INIT(m);
    rc = devctl(fd, DCMD_QCEL_SHED, &m, sizeof m, NULL);
    if (rc == 0 && count) *count = m.count;
    return rc;
}

int qcel_at_risk(int fd, const char *text)
{
    qcel_atrisk_t m;
    INIT(m);
    strncpy(m.text, text, sizeof m.text - 1);
    return devctl(fd, DCMD_QCEL_AT_RISK, &m, sizeof m, NULL);
}

int qcel_subscribe(int fd, uint32_t kind, const struct sigevent *ev)
{
    qcel_subscribe_t m;
    INIT(m);
    if (sizeof *ev > sizeof m.ev) return EINVAL;
    m.kind = kind;
    memcpy(m.ev, ev, sizeof *ev);
    return devctl(fd, DCMD_QCEL_SUBSCRIBE, &m, sizeof m, NULL);
}

int qcel_thermal_get(int fd, qcel_thermal_t *out) { return devctl(fd, DCMD_QCEL_THERMAL_GET, out, sizeof *out, NULL); }

int qcel_profile_set(int fd, const qcel_profile_t *p)
{
    qcel_profile_t m = *p;
    m.hdr.abi_major = QCEL_ABI_MAJOR; m.hdr.abi_minor = QCEL_ABI_MINOR; m.hdr.size = (uint32_t)sizeof m;
    return devctl(fd, DCMD_QCEL_PROFILE_SET, &m, sizeof m, NULL);
}

int qcel_profile_clear(int fd)
{
    qcel_hdr h;
    h.abi_major = QCEL_ABI_MAJOR; h.abi_minor = QCEL_ABI_MINOR; h.size = (uint32_t)sizeof h;
    return devctl(fd, DCMD_QCEL_PROFILE_CLEAR, &h, sizeof h, NULL);
}

int qcel_stats(int fd, qcel_stats_t *out)
{
    return devctl(fd, DCMD_QCEL_STATS, out, sizeof *out, NULL);
}

#ifdef QCEL_TEST_HOOKS
int qcel_test(int fd, uint32_t kind, uint64_t arg)
{
    qcel_test_t m;
    INIT(m);
    m.kind = kind;
    m.arg = arg;
    return devctl(fd, DCMD_QCEL_TEST, &m, sizeof m, NULL);
}
#endif
