/* Smallest complete client: share two buffers with the driver, run one RELU job, check the result. */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../../lib/libqcel.c"

static int shared(uint64_t size, int8_t **mem)
{
    int fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    if (fd < 0 || ftruncate(fd, (off_t)size) != 0) return -1;
    *mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    return *mem == MAP_FAILED ? -1 : fd;
}

int main(void)
{
    int8_t *in, *out;
    int fd, rc, i, bad = 0, in_fd = shared(4096, &in), out_fd = shared(4096, &out);
    uint32_t in_id, out_id;
    qcel_submit_t req;
    qcel_wait_t done;

    if (in_fd < 0 || out_fd < 0) return 2;
    for (i = 0; i < 64; i++) in[i] = (int8_t)(i * 5 - 160); /* negative and positive values */
    if ((rc = qcel_open("/dev/qcel/0", &fd)) || (rc = qcel_import(fd, in_fd, 4096, &in_id)) ||
        (rc = qcel_import(fd, out_fd, 4096, &out_id))) { printf("M3 example: FAIL setup rc %d\n", rc); return 1; }
    memset(&req, 0, sizeof req);
    req.op = QCEL_OP_RELU_INT8;
    req.in.buf_id = in_id;  req.in.len = 64;
    req.out.buf_id = out_id; req.out.len = 64;
    if ((rc = qcel_submit(fd, &req)) || (rc = qcel_wait(fd, req.job_id, &done))) {
        printf("M3 example: FAIL job rc %d\n", rc);
        return 1;
    }
    for (i = 0; i < 64; i++) bad += out[i] != (in[i] > 0 ? in[i] : 0);
    printf("M3 example: %s status %u, %d wrong values\n", (!bad && done.status == QCEL_E_OK) ? "PASS" : "FAIL", done.status, bad);
    return bad || done.status != QCEL_E_OK;
}
