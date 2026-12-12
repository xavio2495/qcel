#include "../../confine/plan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static const char *edu_manifest =
    "[device]\n"
    "pci = \"0000:00:03.0\"\n"
    "bars = [0]\n"
    "irq = \"msi:0-2\"\n"
    "path = \"/dev/qcel/0\"\n"
    "[dma]\n"
    "pool = \"/memory/below4G\"\n"
    "window = \"64M\"\n"
    "confine = \"open-contexts\"\n"
    "[security]\n"
    "secpol_type = \"qcel_drv_t\"\n"
    "abilities = [\"priority\"]\n";

static qcel_pci_facts edu_facts(void)
{
    qcel_pci_facts f;
    memset(&f, 0, sizeof f);
    f.bar[0].base = 0xfea00000u;
    f.bar[0].size = 0x100000u;
    f.irq[0] = 258; f.irq[1] = 259; f.irq[2] = 260;
    f.n_irq = 3;
    return f;
}

static qcel_manifest parse_or_die(const char *t)
{
    qcel_manifest m;
    unsigned line = 0;
    int rc = qcel_manifest_parse(t, strlen(t), &m, &line);
    if (rc) { printf("FAIL manifest parse rc %d line %u\n", rc, line); exit(1); }
    return m;
}

static char *slurp(const char *path, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    char *b;
    long n;
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) || (n = ftell(fp)) < 0 || fseek(fp, 0, SEEK_SET)) { fclose(fp); return NULL; }
    b = malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, fp) != (size_t)n) { free(b); fclose(fp); return NULL; }
    b[n] = 0;
    *len = (size_t)n;
    fclose(fp);
    return b;
}

static void table(void)
{
    qcel_manifest m = parse_or_die(edu_manifest), m2;
    qcel_pci_facts f = edu_facts(), g;
    qcel_plan p;

    CHECK(qcel_confine_plan(&m, &f, &p) == QCEL_PLAN_OK);
    CHECK(p.n == 4);
    CHECK(p.op[0].kind == QCEL_AB_MEM_PHYS && p.op[0].start == 0xfea00000u && p.op[0].end == 0xfeafffffu);
    CHECK(p.op[1].kind == QCEL_AB_INTERRUPT && p.op[1].start == 258 && p.op[1].end == 260);
    CHECK(p.op[2].kind == QCEL_AB_NAMED && strcmp(p.op[2].name, "pathspace") == 0);
    CHECK(p.op[3].kind == QCEL_AB_NAMED && strcmp(p.op[3].name, "priority") == 0);

    g = f; g.irq[1] = 300; g.irq[2] = 301;                 /* gap: two interrupt grants */
    CHECK(qcel_confine_plan(&m, &g, &p) == QCEL_PLAN_OK && p.op[1].end == 258 && p.op[2].start == 300 && p.op[2].end == 301);
    g = f; g.irq[2] = 2147483647; g.irq[1] = 2147483646;    /* no signed overflow at the top */
    CHECK(qcel_confine_plan(&m, &g, &p) == QCEL_PLAN_OK);

    g = f; g.bar[0].size = 0;                              /* BAR missing */
    CHECK(qcel_confine_plan(&m, &g, &p) == QCEL_PLAN_E_BAR && p.n == 0);
    g = f; g.bar[0].size = 0x180000;                       /* not a power of two */
    CHECK(qcel_confine_plan(&m, &g, &p) == QCEL_PLAN_E_BARSHAPE);
    g = f; g.bar[0].base = 0xfea80000u;                    /* not size-aligned */
    CHECK(qcel_confine_plan(&m, &g, &p) == QCEL_PLAN_E_BARSHAPE);
    g = f; g.bar[0].size = 256; g.bar[0].base = 0xfea00000u; /* below a page */
    CHECK(qcel_confine_plan(&m, &g, &p) == QCEL_PLAN_E_BARSHAPE);
    g = f; g.bar[0].base = 0;
    CHECK(qcel_confine_plan(&m, &g, &p) == QCEL_PLAN_E_BARSHAPE);
    g = f; g.bar[0].base = 0xfffffffffff00000ull; g.bar[0].size = 0x100000; /* top of space: fits exactly */
    CHECK(qcel_confine_plan(&m, &g, &p) == QCEL_PLAN_OK && p.op[0].end == UINT64_MAX);
    g = f; g.n_irq = 2;                                    /* manifest wants 3 vectors */
    CHECK(qcel_confine_plan(&m, &g, &p) == QCEL_PLAN_E_IRQ);
    g = f; g.irq[1] = -1;
    CHECK(qcel_confine_plan(&m, &g, &p) == QCEL_PLAN_E_IRQ);
    g = f; g.n_irq = 200;                                  /* corrupt count */
    CHECK(qcel_confine_plan(&m, &g, &p) == QCEL_PLAN_E_IRQ);

    {
        static const char *denied[] = { "io", "mem_phys", "interrupt", "spawn_setuid", "setuid", "pathspace", "prot_exec" };
        for (unsigned i = 0; i < sizeof denied / sizeof denied[0]; i++) {
            m2 = m;
            strcpy(m2.abilities[0], denied[i]);
            CHECK(qcel_confine_plan(&m2, &f, &p) == QCEL_PLAN_E_ABILITY);
        }
        m2 = m; m2.n_abilities = 2; strcpy(m2.abilities[1], "priority"); /* repeated */
        CHECK(qcel_confine_plan(&m2, &f, &p) == QCEL_PLAN_E_ABILITY);
    }
    CHECK(qcel_confine_plan(NULL, &f, &p) == QCEL_PLAN_E_ARG);
    CHECK(qcel_confine_plan(&m, NULL, &p) == QCEL_PLAN_E_ARG);
    CHECK(qcel_confine_plan(&m, &f, NULL) == QCEL_PLAN_E_ARG);
}

static void golden(void)
{
    qcel_manifest m = parse_or_die(edu_manifest);
    qcel_pci_facts f = edu_facts();
    qcel_plan p;
    char out[4096], small[64];
    size_t glen = 0;
    char *want = slurp("tests/host/golden/secpol_edu.txt", &glen);
    int n;

    CHECK(want != NULL);
    CHECK(qcel_confine_plan(&m, &f, &p) == QCEL_PLAN_OK);
    n = qcel_secpol_render(&m, &p, out, sizeof out);
    CHECK(n > 0 && (size_t)n == glen && memcmp(out, want, glen) == 0);
    for (unsigned cap = 1; cap <= (unsigned)n; cap++) {    /* every too-small buffer fails cleanly */
        CHECK(qcel_secpol_render(&m, &p, small, cap < sizeof small ? cap : sizeof small) == -1 || cap > sizeof small);
    }
    CHECK(qcel_secpol_render(&m, &p, out, (unsigned)n + 1) == n);
    CHECK(qcel_secpol_render(&m, &p, out, (unsigned)n) == -1 && out[0] == 0);
    free(want);
}

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

/* Whatever the device reports, an accepted plan grants exactly the manifest's BARs (whole, page
   aligned), only the manifest's vectors, and no ability outside the derived set and allow-list. */
static void property(void)
{
    unsigned ok = 0, refused = 0;
    for (unsigned round = 0; round < 100000; round++) {
        qcel_manifest m = parse_or_die(edu_manifest);
        qcel_pci_facts f;
        qcel_plan p;
        char out[4096];
        memset(&f, 0, sizeof f);
        for (unsigned b = 0; b < QCEL_MF_MAX_BARS; b++) {
            unsigned sh = (unsigned)(rnd() % 40);
            f.bar[b].size = rnd() % 5 ? (uint64_t)1 << sh : rnd();
            f.bar[b].base = rnd() % 3 ? (rnd() & ~((f.bar[b].size ? f.bar[b].size : 1) - 1)) : rnd();
        }
        f.n_irq = (uint8_t)(rnd() % 40);
        for (unsigned i = 0; i < QCEL_PLAN_MAX_IRQ; i++) f.irq[i] = rnd() % 8 ? (int32_t)(256 + rnd() % 64) : -(int32_t)(rnd() % 3);
        m.n_bars = (uint8_t)(1 + rnd() % 3);
        for (unsigned i = 0; i < m.n_bars; i++) m.bars[i] = (uint8_t)(rnd() % 6);
        m.irq_first = (uint8_t)(rnd() % 4);
        m.irq_count = (uint8_t)(rnd() % 5);

        if (qcel_confine_plan(&m, &f, &p) != QCEL_PLAN_OK) { refused++; CHECK(p.n == 0); continue; }
        ok++;
        for (unsigned i = 0; i < p.n; i++) {
            const qcel_ability_op *o = &p.op[i];
            if (o->kind == QCEL_AB_MEM_PHYS) {
                unsigned found = 0;
                for (unsigned k = 0; k < m.n_bars; k++) {
                    unsigned b = m.bars[k];
                    if (o->start == f.bar[b].base && o->end == f.bar[b].base + f.bar[b].size - 1) found = 1;
                }
                CHECK(found && (o->start & 4095) == 0 && ((o->end + 1) & 4095) == 0);
            } else if (o->kind == QCEL_AB_INTERRUPT) {
                CHECK(o->start <= o->end);
                for (uint64_t v = o->start; v <= o->end; v++) {
                    unsigned found = 0;
                    for (unsigned k = m.irq_first; k < (unsigned)m.irq_first + m.irq_count; k++)
                        if (f.irq[k] >= 0 && (uint64_t)f.irq[k] == v) found = 1;
                    CHECK(found);
                }
            } else {
                CHECK(o->kind == QCEL_AB_NAMED);
                CHECK(strcmp(o->name, "pathspace") == 0 || strcmp(o->name, "priority") == 0);
            }
        }
        CHECK(qcel_secpol_render(&m, &p, out, sizeof out) > 0);
    }
    CHECK(ok > 1000 && refused > 1000);
    printf("plan: ok (table, golden secpol, %u accepted / %u refused random device facts)\n", ok, refused);
}

int main(void)
{
    table();
    golden();
    property();
    return 0;
}
