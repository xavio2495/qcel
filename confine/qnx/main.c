/*
 * qcel-confine: starts a driver with only the abilities its manifest derives.
 *   qcel-confine <manifest> -- <driver> [args...]    confine and run (QNX target)
 *   qcel-confine --plan <manifest>                   print the plan for the live device (QNX target)
 *   qcel-confine --secpol <manifest> --facts <file> [--stamp <out>]
 *                                                    print the secpol fragment (any host); --stamp also writes the facts stamp
 *   qcel-confine --write-stamp <manifest> <out>        write the stamp of the device's LIVE facts (QNX target)
 *   qcel-confine --verify-stamp <manifest> --facts <file> <stamp>
 *                                                    check a stamp against facts (any host): exit 0, or 125 with the reason
 * A manifest that names a stamp ([security] stamp) is launched only if the device's live facts give exactly that stamp.
 */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../facts.h"
#include "../stamp.h"
#ifdef __QNXNTO__
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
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

/* The refusal when the live facts are not the ones the policy was generated from. Exit status 125, like every launch refusal. */
static int stale(const char *why)
{
    fprintf(stderr, "qcel-confine: device facts changed since the policy was generated: regenerate it (%s)\n", why);
    return QCEL_STAMP_REFUSED;
}

/* Compares the stamp file with the stamp of this plan. The file is hostile input: bounded, strict, digest-checked (see stamp.h). */
static int check_stamp(const qcel_manifest *m, const qcel_plan *p, const char *path)
{
    static char live[QCEL_STAMP_MAX + 1], stored[QCEL_STAMP_MAX + 2];
    size_t n = 0;
    int rc;
#ifdef __QNXNTO__
    struct stat st;
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    ssize_t r;

    if (fd < 0) { char w[160]; snprintf(w, sizeof w, "stamp %s: %s", path, strerror(errno)); return stale(w); }
    /* the stamp is a trust anchor: a regular file only root can write, or it proves nothing */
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
            FILE *sf;
            int sn = qcel_stamp_render(&m, &p, st, sizeof st);
            if (sn < 0 || !(sf = fopen(argv[6], "wb")) || fwrite(st, 1, (size_t)sn, sf) != (size_t)sn || fclose(sf) != 0) {
                fprintf(stderr, "qcel-confine: cannot write the stamp %s\n", argv[6]);
                return 2;
            }
        }
        return 0;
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
    if (argc == 4 && !strcmp(argv[1], "--write-stamp")) {
        static char st[QCEL_STAMP_MAX + 1];
        FILE *sf;
        int sn;
        if (load_manifest(argv[2], &m) || qcel_resolve_facts(&m, &f) || make_plan(&m, &f, &p)) return 2;
        sn = qcel_stamp_render(&m, &p, st, sizeof st);
        if (sn < 0 || !(sf = fopen(argv[3], "wb")) || fwrite(st, 1, (size_t)sn, sf) != (size_t)sn || fclose(sf) != 0) {
            fprintf(stderr, "qcel-confine: cannot write the stamp %s\n", argv[3]);
            return 2;
        }
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--plan")) {
        int bad;
        if (load_manifest(argv[2], &m) || qcel_resolve_facts(&m, &f)) return 2;
        bad = make_plan(&m, &f, &p);
        if (!bad) print_plan(&p);
        return bad ? 2 : 0;
    }
    if (argc >= 4 && strcmp(argv[2], "--") == 0 && argv[1][0] != '-') {
        if (load_manifest(argv[1], &m) || qcel_resolve_facts(&m, &f) || make_plan(&m, &f, &p)) return QCEL_LAUNCH_FAILED;
        if (m.stamp[0] && check_stamp(&m, &p, m.stamp)) return QCEL_LAUNCH_FAILED;
        return qcel_launch(&p, &argv[3]);
    }
#else
    (void)print_plan;
#endif
    fprintf(stderr, "usage: qcel-confine <manifest> -- <driver> [args...]\n"
                    "       qcel-confine --plan <manifest>\n"
                    "       qcel-confine --secpol <manifest> --facts <file> [--stamp <out>]\n"
                    "       qcel-confine --write-stamp <manifest> <out>\n"
                    "       qcel-confine --verify-stamp <manifest> --facts <file> <stamp>\n");
    return 2;
}
