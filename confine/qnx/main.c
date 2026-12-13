#define _POSIX_C_SOURCE 200809L   /* O_NOFOLLOW, fchmod, openat under a strict -std=c99 host build */
#define _XOPEN_SOURCE 700
/*
 * qcel-confine: starts a driver with only the abilities its manifest derives.
 *   qcel-confine <manifest> -- <driver> [args...]    confine and run (QNX target)
 *   qcel-confine --plan <manifest>                   print the plan for the live device (QNX target)
 *   qcel-confine --secpol <manifest> --facts <file> [--stamp <out>]
 *                                                    print the secpol fragment (any host); --stamp also writes the facts stamp
 *   qcel-confine --write-stamp <manifest> <out>      test builds only (-DQCEL_TEST_HOOKS): write the stamp of the device's LIVE facts
 *   qcel-confine --verify-stamp <manifest> --facts <file> <stamp>
 *                                                    check a stamp against facts (any host): exit 0, or 125 with the reason
 * A manifest that names a security type must also name a stamp ([security] stamp), and is launched only if the device's live facts
 * give exactly that stamp: no stamp, no launch. (A launch with the check silently skipped would be the stale-grant hole again.)
 *   qcel-confine --launch-check <manifest> --facts <file>
 *                                                    everything the launcher decides before it spawns, on given facts (any host)
 */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../facts.h"
#include "../stamp.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __QNXNTO__
#include "launch.h"
#endif

static char *slurp(const char *path, size_t max, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *b;
    if (!f) { fprintf(stderr, "qcel-confine: %s: %s\n", path, strerror(errno)); return NULL; }
    b = malloc(max + 1);
    if (!b) { fclose(f); return NULL; }
    *len = fread(b, 1, max + 1, f);
    fclose(f);
    if (*len > max) { fprintf(stderr, "qcel-confine: %s: too large\n", path); free(b); return NULL; }
    return b;
}

static int load_manifest(const char *path, qcel_manifest *m)
{
    size_t n;
    unsigned line = 0;
    char *b = slurp(path, QCEL_MF_MAX_FILE, &n);
    int rc;
    if (!b) return -1;
    rc = qcel_manifest_parse(b, n, m, &line);
    free(b);
    if (rc) { fprintf(stderr, "qcel-confine: %s: manifest error %d at line %u\n", path, rc, line); return -1; }
    return 0;
}

static int make_plan(const qcel_manifest *m, const qcel_pci_facts *f, qcel_plan *p)
{
    int rc = qcel_confine_plan(m, f, p);
    if (rc) fprintf(stderr, "qcel-confine: refusing to confine: plan error %d\n", rc);
    return rc;
}

/* Writes a file so that a reader never sees half of it and nothing is followed: a temporary name in the same directory, created
   exclusively without following links, mode 0644 whatever the umask, written in full, synced, then renamed over the target. */
static int write_atomic(const char *path, const char *data, size_t n)
{
    char tmp[512];
    int fd;
    size_t off = 0;

    if (snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid()) >= (int)sizeof tmp) return -1;
    fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (fd < 0) return -1;
    if (fchmod(fd, 0644) != 0) goto bad;
    while (off < n) {
        ssize_t w = write(fd, data + off, n - off);
        if (w <= 0) goto bad;
        off += (size_t)w;
    }
    if (fsync(fd) != 0) goto bad;
    if (close(fd) != 0) { fd = -1; goto bad; }
    if (rename(tmp, path) != 0) { (void)unlink(tmp); return -1; }
    return 0;
bad:
    if (fd >= 0) close(fd);
    (void)unlink(tmp);
    return -1;
}

/* The refusal when the live facts are not the ones the policy was generated from. Exit status 125, like every launch refusal. */
static int stale(const char *why)
{
    fprintf(stderr, "qcel-confine: device facts changed since the policy was generated: regenerate it (%s)\n", why);
    return QCEL_STAMP_REFUSED;
}

/* Compares the stamp file with the stamp of this plan. The file is hostile input: bounded, strict, digest-checked (see stamp.h).
   On the target the stamp is also a trust anchor, so it and the directory that holds it must be root's and nobody else's to change:
   otherwise a root-owned file could be swapped by a rename in a directory others can write. */
static int check_stamp(const qcel_manifest *m, const qcel_plan *p, const char *path)
{
    static char live[QCEL_STAMP_MAX + 1], stored[QCEL_STAMP_MAX + 2];
    size_t n = 0;
    int rc;
#ifdef __QNXNTO__
    struct stat st;
    char dir[QCEL_MF_PATH_LEN + 1];
    const char *slash = strrchr(path, '/');
    int dfd, fd;
    ssize_t r;

    if (!slash || slash == path || (size_t)(slash - path) >= sizeof dir) return stale("the stamp path has no usable directory");
    memcpy(dir, path, (size_t)(slash - path)); dir[slash - path] = '\0';
    dfd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dfd < 0) { char w[200]; snprintf(w, sizeof w, "stamp directory %s: %s", dir, strerror(errno)); return stale(w); }
    if (fstat(dfd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022)) { close(dfd); return stale("the stamp's directory is not root-owned and closed to others"); }
    fd = openat(dfd, slash + 1, O_RDONLY | O_NOFOLLOW);
    close(dfd);
    if (fd < 0) { char w[200]; snprintf(w, sizeof w, "stamp %s: %s", path, strerror(errno)); return stale(w); }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022)) { close(fd); return stale("the stamp is not a root-owned file others cannot write"); }
    while ((r = read(fd, stored + n, sizeof stored - n)) > 0 && n < sizeof stored) n += (size_t)r;
    close(fd);
#else
    FILE *f = fopen(path, "rb");

    if (!f) { char w[160]; snprintf(w, sizeof w, "stamp %s: %s", path, strerror(errno)); return stale(w); }
    n = fread(stored, 1, sizeof stored, f);
    fclose(f);
#endif
    if (qcel_stamp_render(m, p, live, sizeof live) < 0) return stale("the live facts cannot be rendered");
    stored[n < sizeof stored ? n : sizeof stored - 1] = '\0';
    rc = qcel_stamp_check(stored, n, live);
    return rc == QCEL_STAMP_OK ? 0 : stale(qcel_stamp_why(rc));
}

/* Everything the launcher decides before it spawns anything. A manifest that names a security type but no stamp is refused: skipping the
   check for want of a stamp would leave exactly the stale grant the stamp exists to catch. */
static int preflight(const qcel_manifest *m, const qcel_plan *p)
{
    if (!m->stamp[0]) {
        if (m->secpol_type[0]) {
            fprintf(stderr, "qcel-confine: this manifest runs under a policy type but names no facts stamp ([security] stamp): refusing\n");
            return QCEL_STAMP_REFUSED;
        }
        return 0;
    }
    return check_stamp(m, p, m->stamp);
}

static void print_plan(const qcel_plan *p)
{
    unsigned i;
    for (i = 0; i < p->n; i++) {
        const qcel_ability_op *o = &p->op[i];
        if (o->kind == QCEL_AB_MEM_PHYS) printf("mem_phys %#" PRIx64 "-%#" PRIx64 "\n", o->start, o->end);
        else if (o->kind == QCEL_AB_INTERRUPT) printf("interrupt %" PRIu64 "-%" PRIu64 "\n", o->start, o->end);
        else printf("ability %s\n", o->name);
    }
}

int main(int argc, char **argv)
{
    qcel_manifest m;
    qcel_pci_facts f;
    qcel_plan p;

    if ((argc == 5 || argc == 7) && !strcmp(argv[1], "--secpol") && !strcmp(argv[3], "--facts") && (argc == 5 || !strcmp(argv[5], "--stamp"))) {
        size_t n;
        unsigned line = 0;
        char out[4096], *b;
        int rc;
        if (load_manifest(argv[2], &m)) return 2;
        if (!(b = slurp(argv[4], QCEL_FACTS_MAX_FILE, &n))) return 2;
        rc = qcel_facts_parse(b, n, &f, &line);
        free(b);
        if (rc) { fprintf(stderr, "qcel-confine: %s: facts error %d at line %u\n", argv[4], rc, line); return 2; }
        if (make_plan(&m, &f, &p)) return 2;
        if (qcel_secpol_render(&m, &p, out, sizeof out) < 0) { fprintf(stderr, "qcel-confine: secpol too large\n"); return 2; }
        fputs(out, stdout);
        if (argc == 7) {
            static char st[QCEL_STAMP_MAX + 1];
            int sn = qcel_stamp_render(&m, &p, st, sizeof st);
            if (sn < 0 || write_atomic(argv[6], st, (size_t)sn) != 0) {
                fprintf(stderr, "qcel-confine: cannot write the stamp %s\n", argv[6]);
                return 2;
            }
        }
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "--launch-check") && !strcmp(argv[3], "--facts")) {
        size_t n;
        unsigned line = 0;
        char *b;
        int rc;
        if (load_manifest(argv[2], &m)) return 2;
        if (!(b = slurp(argv[4], QCEL_FACTS_MAX_FILE, &n))) return 2;
        rc = qcel_facts_parse(b, n, &f, &line);
        free(b);
        if (rc) { fprintf(stderr, "qcel-confine: %s: facts error %d at line %u\n", argv[4], rc, line); return 2; }
        if (make_plan(&m, &f, &p)) return 2;
        return preflight(&m, &p);
    }
    if (argc == 6 && !strcmp(argv[1], "--verify-stamp") && !strcmp(argv[3], "--facts")) {
        size_t n;
        unsigned line = 0;
        char *b;
        int rc;
        if (load_manifest(argv[2], &m)) return 2;
        if (!(b = slurp(argv[4], QCEL_FACTS_MAX_FILE, &n))) return 2;
        rc = qcel_facts_parse(b, n, &f, &line);
        free(b);
        if (rc) { fprintf(stderr, "qcel-confine: %s: facts error %d at line %u\n", argv[4], rc, line); return 2; }
        if (make_plan(&m, &f, &p)) return 2;
        return check_stamp(&m, &p, argv[5]);
    }
#ifdef __QNXNTO__
#ifdef QCEL_TEST_HOOKS
    /* Not in a shipped launcher: with it, one command would turn a launcher's refusal (the device's vectors moved since the policy was
       generated) into a pass while the compiled policy still holds the old numbers. Stamps are made on the build host, from the facts. */
    if (argc == 4 && !strcmp(argv[1], "--write-stamp")) {
        static char st[QCEL_STAMP_MAX + 1];
        int sn;
        if (load_manifest(argv[2], &m) || qcel_resolve_facts(&m, &f) || make_plan(&m, &f, &p)) return 2;
        sn = qcel_stamp_render(&m, &p, st, sizeof st);
        if (sn < 0 || write_atomic(argv[3], st, (size_t)sn) != 0) {
            fprintf(stderr, "qcel-confine: cannot write the stamp %s\n", argv[3]);
            return 2;
        }
        return 0;
    }
#endif
    if (argc == 3 && !strcmp(argv[1], "--plan")) {
        int bad;
        if (load_manifest(argv[2], &m) || qcel_resolve_facts(&m, &f)) return 2;
        bad = make_plan(&m, &f, &p);
        if (!bad) print_plan(&p);
        return bad ? 2 : 0;
    }
    if (argc >= 4 && strcmp(argv[2], "--") == 0 && argv[1][0] != '-') {
        if (load_manifest(argv[1], &m) || qcel_resolve_facts(&m, &f) || make_plan(&m, &f, &p)) return QCEL_LAUNCH_FAILED;
        if (preflight(&m, &p)) return QCEL_LAUNCH_FAILED;
        return qcel_launch(&p, m.secpol_type, &argv[3]);
    }
#else
    (void)print_plan;
#endif
    fprintf(stderr, "usage: qcel-confine <manifest> -- <driver> [args...]\n"
                    "       qcel-confine --plan <manifest>\n"
                    "       qcel-confine --secpol <manifest> --facts <file> [--stamp <out>]\n"
                    "       qcel-confine --verify-stamp <manifest> --facts <file> <stamp>\n"
                    "       qcel-confine --launch-check <manifest> --facts <file>\n");
    return 2;
}
