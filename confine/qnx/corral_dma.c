#include "corral.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/slog2.h>

int corral_dma_alloc(const char *pool, size_t len, unsigned mask_bits, struct corral_dmabuf *out)
{
    off64_t off;
    size_t contig = 0;
    void *p = MAP_FAILED;
    int fd;

    memset(out, 0, sizeof *out);
    if (len == 0 || len > (1u << 26)) return -EINVAL;
    fd = pool ? posix_typed_mem_open(pool, O_RDWR, POSIX_TYPED_MEM_ALLOCATE_CONTIG) : -1;
    if (fd != -1) {
        p = mmap(NULL, len, PROT_READ | PROT_WRITE | PROT_NOCACHE, MAP_SHARED, fd, 0);
        close(fd);
    }
    if (p == MAP_FAILED) { /* no such pool: contiguous anonymous memory */
        if (pool) corral_log(SLOG2_WARNING, "dma: typed memory '%s' unavailable, using anonymous contiguous memory", pool);
        p = mmap(NULL, len, PROT_READ | PROT_WRITE | PROT_NOCACHE, MAP_PHYS | MAP_ANON | MAP_PRIVATE, NOFD, 0);
        if (p == MAP_FAILED) return -errno;
    }
    if (posix_mem_offset64(p, len, &off, &contig, NULL) != 0 || contig < len) { munmap(p, len); return -EIO; }
    if (mask_bits < 64 && (uint64_t)off + len > ((uint64_t)1 << mask_bits)) { /* the device cannot address it */
        munmap(p, len);
        corral_log(SLOG2_ERROR, "dma: memory at %#llx is beyond the device's %u-bit reach", (unsigned long long)off, mask_bits);
        return -ERANGE;
    }
    memset(p, 0, len);
    out->va = p; out->bus = (uint64_t)off; out->len = len;
    return 0;
}
