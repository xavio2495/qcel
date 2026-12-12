/*
 * qcel-confine: starts a driver with only the abilities its manifest derives.
 *   qcel-confine <manifest> -- <driver> [args...]    confine and run (QNX target)
 *   qcel-confine --plan <manifest>                   print the plan for the live device (QNX target)
 *   qcel-confine --secpol <manifest> --facts <file>  print the secpol fragment (any host)
 */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../facts.h"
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

    if (argc == 5 && !strcmp(argv[1], "--secpol") && !strcmp(argv[3], "--facts")) {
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
        return 0;
    }
#ifdef __QNXNTO__
    if (argc == 3 && !strcmp(argv[1], "--plan")) {
        pci_devhdl_t h;
        int bad;
        if (load_manifest(argv[2], &m) || qcel_resolve_facts(&m, &f, &h)) return 2;
        pci_device_detach(h);
        bad = make_plan(&m, &f, &p);
        if (!bad) print_plan(&p);
        return bad ? 2 : 0;
    }
    if (argc >= 4 && strcmp(argv[2], "--") == 0 && argv[1][0] != '-') {
        pci_devhdl_t h;
        int rc;
        if (load_manifest(argv[1], &m) || qcel_resolve_facts(&m, &f, &h)) return QCEL_LAUNCH_FAILED;
        if (make_plan(&m, &f, &p)) { pci_device_detach(h); return QCEL_LAUNCH_FAILED; }
        rc = qcel_launch(&p, &argv[3]);
        pci_device_detach(h);
        return rc;
    }
#else
    (void)print_plan;
#endif
    fprintf(stderr, "usage: qcel-confine <manifest> -- <driver> [args...]\n"
                    "       qcel-confine --plan <manifest>\n"
                    "       qcel-confine --secpol <manifest> --facts <file>\n");
    return 2;
}
