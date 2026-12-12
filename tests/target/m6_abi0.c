/*
 * A1: a client built against ABI 1.0 (structs and numbers frozen here, not taken from the current header)
 * still works against the current server. Every devctl number is spelled out: size, class 0x05, command,
 * direction (to driver 0x80000000, from driver 0x40000000).
 */
#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

struct hdr0 { uint16_t major, minor; uint32_t size; };
struct version0 { struct hdr0 h; uint16_t drv_major, drv_minor; uint32_t server_pid; };
struct caps0 { struct hdr0 h; uint32_t ops, queue_depth; uint64_t max_job_cycles, blocking_cycles, blocking_model_ns;
               uint32_t macs, dma, overhead, sram, refetch, confine; };
struct import0 { struct hdr0 h; uint64_t shm_handle, size; uint32_t flags, buf_id; };
struct ref0 { uint32_t buf_id, len; uint64_t off; };
struct submit0 { struct hdr0 h; uint16_t op, flags; uint32_t r0; struct ref0 in, wt, out; uint32_t dims[6]; uint64_t job_id, est; };
struct wait0 { struct hdr0 h; uint64_t job_id, timeout_ns; uint16_t status, r0; uint32_t r1; uint64_t cycles, wait_cycles; };

_Static_assert(sizeof(struct hdr0) == 8 && sizeof(struct version0) == 16 && sizeof(struct caps0) == 64, "frozen ABI 1.0 sizes");
_Static_assert(sizeof(struct import0) == 32 && sizeof(struct submit0) == 104 && sizeof(struct wait0) == 48, "frozen ABI 1.0 sizes");

#define D(dir, size, cmd) ((uint32_t)(dir) | ((uint32_t)(size) << 16) | (0x05u << 8) | (cmd))
#define FROM 0x40000000u
#define TOFROM 0xC0000000u
#define DC_VERSION D(FROM, 16, 0xC0)
#define DC_CAPS    D(FROM, 64, 0xC1)
#define DC_IMPORT  D(TOFROM, 32, 0xC2)
#define DC_SUBMIT  D(TOFROM, 104, 0xC4)
#define DC_WAIT    D(TOFROM, 48, 0xC5)

static int failures;

static void report(const char *name, int ok, const char *detail)
{
    printf("A1 %s: %s%s%s\n", name, ok ? "PASS" : "FAIL", detail[0] ? " " : "", detail);
    if (!ok) failures++;
}

static int import(int fd, uint32_t pid, int8_t **mem, uint32_t *id)
{
    struct import0 m;
    shm_handle_t h;
    int s = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600), rc;
    if (s < 0 || ftruncate(s, 4096) != 0) return -1;
    *mem = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, s, 0);
    if (shm_create_handle(s, (pid_t)pid, O_RDWR, &h, 0) != 0) return -1;
    memset(&m, 0, sizeof m);
    m.h.major = 1; m.h.minor = 0; m.h.size = sizeof m;
    m.shm_handle = h; m.size = 4096;
    rc = devctl(fd, DC_IMPORT, &m, sizeof m, NULL);
    shm_delete_handle(h);
    *id = m.buf_id;
    return rc;
}

int main(void)
{
    struct version0 v;
    struct caps0 c;
    struct submit0 s;
    struct wait0 w;
    int8_t *in, *out;
    uint32_t in_id, out_id;
    int fd, rc, i, bad = 0;
    char msg[96];

    setvbuf(stdout, NULL, _IOLBF, 0);
    fd = open("/dev/qcel/0", O_RDWR);
    if (fd < 0) { printf("A1 setup: FAIL open\n"); return 2; }

    memset(&v, 0, sizeof v);
    rc = devctl(fd, DC_VERSION, &v, sizeof v, NULL);
    snprintf(msg, sizeof msg, "rc %d abi %u.%u", rc, v.h.major, v.h.minor);
    report("version", rc == EOK && v.h.major == 1 && v.h.size == 16 && v.server_pid != 0, msg);

    memset(&c, 0, sizeof c);
    rc = devctl(fd, DC_CAPS, &c, sizeof c, NULL);
    snprintf(msg, sizeof msg, "rc %d ops %#x depth %u", rc, c.ops, c.queue_depth);
    report("caps-old-size", rc == EOK && c.ops == 7 && c.queue_depth > 0 && c.macs > 0 && c.h.size == 64, msg);

    if (import(fd, v.server_pid, &in, &in_id) || import(fd, v.server_pid, &out, &out_id)) { printf("A1 import: FAIL\n"); return 1; }
    for (i = 0; i < 64; i++) in[i] = (int8_t)(i * 5 - 150);
    memset(&s, 0, sizeof s);
    s.h.major = 1; s.h.minor = 0; s.h.size = sizeof s;
    s.op = 3; s.in.buf_id = in_id; s.in.len = 64; s.out.buf_id = out_id; s.out.len = 64;
    rc = devctl(fd, DC_SUBMIT, &s, sizeof s, NULL);
    report("submit-old-size", rc == EOK && s.job_id != 0 && s.est > 0, "");
    memset(&w, 0, sizeof w);
    w.h.major = 1; w.h.minor = 0; w.h.size = sizeof w; w.job_id = s.job_id;
    rc = devctl(fd, DC_WAIT, &w, sizeof w, NULL);
    for (i = 0; i < 64; i++) bad += out[i] != (in[i] > 0 ? in[i] : 0);
    snprintf(msg, sizeof msg, "rc %d status %u wrong %d", rc, w.status, bad);
    report("wait-old-size", rc == EOK && w.status == 0 && bad == 0 && w.job_id == s.job_id, msg);

    /* a size the server does not know for the command is refused, not misread */
    rc = devctl(fd, D(FROM, 60, 0xC1), &c, 60, NULL);
    report("unknown-size-refused", rc == EINVAL, "");
    printf("A1 result: %s (%d failed)\n", failures ? "FAIL" : "PASS", failures);
    return failures != 0;
}
