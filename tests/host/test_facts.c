#include "../../confine/facts.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static const char *edu_manifest =
    "[device]\npci = \"0000:00:03.0\"\nbars = [0]\nirq = \"msi:0-2\"\npath = \"/dev/qcel/0\"\n"
    "[dma]\npool = \"/memory/below4G\"\nwindow = \"64M\"\nconfine = \"open-contexts\"\n"
    "[security]\nsecpol_type = \"qcel_drv_t\"\nabilities = [\"rsrcdbmgr\"]\n";

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *b;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    b = malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
    fclose(f);
    *len = (size_t)n;
    return b;
}

static int parse(const char *t, qcel_pci_facts *f, unsigned *line)
{
    return qcel_facts_parse(t, strlen(t), f, line);
}

static void golden_from_facts(void)
{
    qcel_manifest m;
    qcel_pci_facts f;
    qcel_plan p;
    char out[4096];
    size_t flen = 0, glen = 0;
    char *facts = slurp("tests/host/golden/facts_edu.txt", &flen);
    char *want = slurp("tests/host/golden/secpol_edu.txt", &glen);
    unsigned line = 0;

    CHECK(facts && want);
    CHECK(qcel_manifest_parse(edu_manifest, strlen(edu_manifest), &m, &line) == QCEL_MF_OK);
    CHECK(qcel_facts_parse(facts, flen, &f, &line) == QCEL_FACTS_OK);
    CHECK(qcel_confine_plan(&m, &f, &p) == QCEL_PLAN_OK);
    CHECK(qcel_secpol_render(&m, &p, out, sizeof out) == (int)glen && memcmp(out, want, glen) == 0);
    free(facts); free(want);
}

static void table(void)
{
    qcel_pci_facts f;
    unsigned line;
    static const struct { const char *text; int rc; unsigned line; } bad[] = {
        { "bar 0 0x1000\n", QCEL_FACTS_E_SYNTAX, 1 },
        { "bar 0 0x1000 0x1000 extra\n", QCEL_FACTS_E_SYNTAX, 1 },
        { "bar 0 0x1000 0x1000\nbar 0 0x2000 0x1000\n", QCEL_FACTS_E_DUP, 2 },
        { "irq 1 5\nirq 1 6\n", QCEL_FACTS_E_DUP, 2 },
        { "bar 6 0x1000 0x1000\n", QCEL_FACTS_E_VALUE, 1 },
        { "bar 0 0 0x1000\n", QCEL_FACTS_E_VALUE, 1 },
        { "bar 0 0x1000 0\n", QCEL_FACTS_E_VALUE, 1 },
        { "irq 32 5\n", QCEL_FACTS_E_VALUE, 1 },
        { "irq 0 2147483648\n", QCEL_FACTS_E_VALUE, 1 },
        { "bar 0 0x10000000000000000 1\n", QCEL_FACTS_E_SYNTAX, 1 },
        { "bar 0 007 8\n", QCEL_FACTS_E_SYNTAX, 1 },
        { "bar 0 -1 8\n", QCEL_FACTS_E_SYNTAX, 1 },
        { "# ok\nmem 0 1 2\n", QCEL_FACTS_E_KEY, 2 },
        { "barx 0 1 2\n", QCEL_FACTS_E_KEY, 1 },
        { "irq 0 5 # note\nirq\n", QCEL_FACTS_E_KEY, 2 },
        { "irq 0\x01 5\n", QCEL_FACTS_E_CHAR, 1 },
        { "irq 0 \xc3\xa9\n", QCEL_FACTS_E_CHAR, 1 },
        { "ecam 0xb0000000\necam 0xb0000000\n", QCEL_FACTS_E_DUP, 2 },
        { "ecam 0\n", QCEL_FACTS_E_VALUE, 1 },
        { "ecam\n", QCEL_FACTS_E_KEY, 1 },
        { "ecam 0xb0000000 1\n", QCEL_FACTS_E_SYNTAX, 1 },
        { "function 0 3 0\nfunction 0 3 0\n", QCEL_FACTS_E_DUP, 2 },
        { "function 0 32 0\n", QCEL_FACTS_E_VALUE, 1 },
        { "function 0 3 8\n", QCEL_FACTS_E_VALUE, 1 },
        { "function 256 3 0\n", QCEL_FACTS_E_VALUE, 1 },
        { "function 0 3\n", QCEL_FACTS_E_SYNTAX, 1 },
    };
    unsigned i;

    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        line = 0;
        CHECK(parse(bad[i].text, &f, &line) == bad[i].rc);
        CHECK(line == bad[i].line);
        CHECK(f.n_irq == 0 && f.bar[0].size == 0);   /* zeroed on error */
    }
    CHECK(parse("# only a comment\n\n   \t\n", &f, &line) == QCEL_FACTS_OK && f.n_irq == 0 && f.irq[0] == -1);
    CHECK(parse("irq 3 77\nbar 5 0x2000 0x2000", &f, &line) == QCEL_FACTS_OK);   /* no trailing newline */
    CHECK(f.ecam_base == 0 && f.dev == 0);   /* absent means unknown, never guessed */
    CHECK(parse("ecam 0xb0000000\nfunction 5 31 7\n", &f, &line) == QCEL_FACTS_OK && f.ecam_base == 0xb0000000ull && f.bus == 5 && f.dev == 31 && f.func == 7);
    CHECK(parse("irq 3 77\nbar 5 0x2000 0x2000", &f, &line) == QCEL_FACTS_OK);
    CHECK(f.n_irq == 4 && f.irq[3] == 77 && f.irq[0] == -1 && f.bar[5].base == 0x2000 && f.bar[5].size == 0x2000);
    CHECK(qcel_facts_parse("a\0b", 3, &f, &line) == QCEL_FACTS_E_CHAR);
    {
        static char big[QCEL_FACTS_MAX_FILE + 1], longl[QCEL_FACTS_MAX_LINE + 2];
        memset(big, '#', sizeof big);
        CHECK(qcel_facts_parse(big, QCEL_FACTS_MAX_FILE + 1, &f, &line) == QCEL_FACTS_E_TOOBIG);
        memset(longl, '#', QCEL_FACTS_MAX_LINE + 1);
        CHECK(qcel_facts_parse(longl, QCEL_FACTS_MAX_LINE + 1, &f, &line) == QCEL_FACTS_E_LINE);
    }
    CHECK(qcel_facts_parse(NULL, 0, NULL, NULL) == QCEL_FACTS_E_ARG);
    CHECK(qcel_facts_parse(NULL, 4, &f, NULL) == QCEL_FACTS_E_ARG);
}

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

/* Random edits of a valid file: never crash, and an accepted result stays inside the declared limits. */
static void mutate(void)
{
    static const char seed[] = "bar 0 0xfea00000 0x100000\nirq 0 258\nirq 1 259\necam 0xb0000000\nfunction 0 3 0\n";
    unsigned i, ok = 0;

    for (i = 0; i < 50000; i++) {
        char b[128];
        qcel_pci_facts f;
        size_t n = sizeof seed - 1;
        unsigned k;
        memcpy(b, seed, n);
        for (k = (unsigned)(rnd() % 4); k; k--) b[rnd() % n] = "0x \n#bir9q-\t"[rnd() % 12];
        if (qcel_facts_parse(b, n, &f, NULL) == QCEL_FACTS_OK) {
            unsigned j;
            ok++;
            CHECK(f.n_irq <= QCEL_PLAN_MAX_IRQ);
            for (j = 0; j < QCEL_MF_MAX_BARS; j++) CHECK((f.bar[j].base == 0) == (f.bar[j].size == 0));
            for (j = 0; j < QCEL_PLAN_MAX_IRQ; j++) CHECK(f.irq[j] >= -1);
        }
    }
    CHECK(ok > 100);
}

int main(void)
{
    golden_from_facts();
    table();
    mutate();
    printf("facts: ok (golden secpol from a facts file, %zu error cases, random edits)\n", (size_t)26);
    return 0;
}
