#include "../../confine/manifest.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static const char GOOD[] =
    "# driver instance\n"
    "[device]\n"
    "pci  = \"0000:00:04.0\"\n"
    "bars = [0, 2]\n"
    "irq  = \"msi:0-2\"\n"
    "path = \"/dev/qcel/0\"\n"
    "\n"
    "[dma]\n"
    "pool    = \"/memory/below4G/ram/below1G\"   # comment\n"
    "window  = \"64M\"\n"
    "confine = \"open-contexts\"\n"
    "[accel]\n"
    "max_job_cycles = 2_000_000\n"
    "queue_depth    = 1\n"
    "ist_priority   = 200\n"
    "allowed_modes  = [\"quiet\", \"balanced\", \"deadline-first\"]\n"
    "[security]\n"
    "secpol_type = \"qcel_drv_t\"\n"
    "abilities   = []\n";

static int parse(const char *s, unsigned *line)
{
    qcel_manifest m;
    return qcel_manifest_parse(s, strlen(s), &m, line);
}

/* GOOD with one line replaced */
static int with(const char *from, const char *to, unsigned *line)
{
    char buf[2048];
    const char *at = strstr(GOOD, from);
    size_t pre;
    CHECK(at);
    pre = (size_t)(at - GOOD);
    CHECK(pre + strlen(to) + strlen(at + strlen(from)) < sizeof buf);
    memcpy(buf, GOOD, pre);
    strcpy(buf + pre, to);
    strcat(buf, at + strlen(from));
    return parse(buf, line);
}

static const struct { const char *from, *to; int code; unsigned line; } bad[] = {
    { "bars = [0, 2]", "bars = [0, 2]\nmode = \"0640\"\ngid = 70", QCEL_MF_OK, 0 },
    { "bars = [0, 2]", "bars = [0, 2]\nmode = \"4755\"", QCEL_MF_E_VALUE, 5 },
    { "bars = [0, 2]", "bars = [0, 2]\nmode = \"0666x\"", QCEL_MF_E_VALUE, 5 },
    { "bars = [0, 2]", "bars = [0, 2]\nmode = \"0000\"", QCEL_MF_E_VALUE, 5 },
    { "bars = [0, 2]", "bars = [0, 2]\nmode = \"0689\"", QCEL_MF_E_VALUE, 5 },
    { "bars = [0, 2]", "bars = [0, 2]\ngid = 4294967296", QCEL_MF_E_VALUE, 5 },
    { "bars = [0, 2]", "bars = [0, 2]\ngid = -1", QCEL_MF_E_NUM, 5 },
    { "abilities   = []", "abilities   = []\ncontroller_type = \"qcel_modes_t\"\ncontroller_uid = 0", QCEL_MF_OK, 0 },
    { "abilities   = []", "abilities   = []\ncontroller_type = \"1bad\"", QCEL_MF_E_VALUE, 20 },
    { "abilities   = []", "abilities   = []\ncontroller_uid = 4294967296", QCEL_MF_E_VALUE, 20 },
    { "abilities   = []", "abilities   = []\ncontroller_uid = 5\ncontroller_uid = 6", QCEL_MF_E_DUP, 21 },
    { "queue_depth    = 1", "queue_depth    = 1\nf_nominal_hz = 2_000_000_000", QCEL_MF_OK, 0 },
    { "queue_depth    = 1", "queue_depth    = 1\nf_nominal_hz = 10", QCEL_MF_E_VALUE, 15 },
    { "queue_depth    = 1", "queue_depth    = 1\nf_nominal_hz = 20000000000", QCEL_MF_E_VALUE, 15 },
    { "bars = [0, 2]", "bars = [0, 0]", QCEL_MF_E_LIST, 4 },
    { "bars = [0, 2]", "bars = [6]", QCEL_MF_E_VALUE, 4 },
    { "bars = [0, 2]", "bars = []", QCEL_MF_E_VALUE, 4 },
    { "bars = [0, 2]", "bars = [0, 1, 2, 3, 4, 5, 6]", QCEL_MF_E_LIST, 4 },
    { "bars = [0, 2]", "bars = [+1]", QCEL_MF_E_NUM, 4 },
    { "bars = [0, 2]", "bars = [-1]", QCEL_MF_E_NUM, 4 },
    { "bars = [0, 2]", "bars = [01]", QCEL_MF_E_NUM, 4 },
    { "bars = [0, 2]", "bars = [0x1]", QCEL_MF_OK, 0 },
    { "bars = [0, 2]", "bars = [0X1]", QCEL_MF_E_NUM, 4 },
    { "bars = [0, 2]", "bars = [1__0]", QCEL_MF_E_NUM, 4 },
    { "bars = [0, 2]", "bars = [1_]", QCEL_MF_E_NUM, 4 },
    { "bars = [0, 2]", "bars = [0 2]", QCEL_MF_E_SYNTAX, 4 },
    { "bars = [0, 2]", "bars = [0, 2", QCEL_MF_E_SYNTAX, 4 },
    { "bars = [0, 2]", "bars = [0, 2] x", QCEL_MF_E_SYNTAX, 4 },
    { "bars = [0, 2]", "bars = 0", QCEL_MF_E_VALUE, 4 },
    { "bars = [0, 2]", "bars = [0, 2]\nbars = [1]", QCEL_MF_E_DUP, 5 },
    { "bars = [0, 2]", "bars = [0, 2]\nbogus = 1", QCEL_MF_E_KEY, 5 },
    { "\"0000:00:04.0\"", "\"0000:00:04.8\"", QCEL_MF_E_VALUE, 3 },
    { "\"0000:00:04.0\"", "\"zzzz:zzzz\"", QCEL_MF_E_VALUE, 3 },
    { "\"0000:00:04.0\"", "\"1af4:1000\"", QCEL_MF_OK, 0 },
    { "\"msi:0-2\"", "\"msi:2-0\"", QCEL_MF_E_VALUE, 5 },
    { "\"msi:0-2\"", "\"msi:0-32\"", QCEL_MF_E_VALUE, 5 },
    { "\"msi:0-2\"", "\"msi:7\"", QCEL_MF_OK, 0 },
    { "\"msi:0-2\"", "\"intx:0\"", QCEL_MF_E_VALUE, 5 },
    { "\"msi:0-2\"", "\"msi:99999999999999999999999\"", QCEL_MF_E_NUM, 5 },
    { "\"/dev/qcel/0\"", "\"dev/qcel/0\"", QCEL_MF_E_PATH, 6 },
    { "\"/dev/qcel/0\"", "\"/dev/../qcel\"", QCEL_MF_E_PATH, 6 },
    { "\"/dev/qcel/0\"", "\"/dev/./qcel\"", QCEL_MF_E_PATH, 6 },
    { "\"/dev/qcel/0\"", "\"/dev//qcel\"", QCEL_MF_E_PATH, 6 },
    { "\"/dev/qcel/0\"", "\"/dev/qcel/\"", QCEL_MF_E_PATH, 6 },
    { "\"/dev/qcel/0\"", "\"/\"", QCEL_MF_E_PATH, 6 },
    { "\"/dev/qcel/0\"", "\"/dev/qc el\"", QCEL_MF_E_PATH, 6 },
    { "\"/dev/qcel/0\"", "\"/dev/qcel/0", QCEL_MF_E_VALUE, 6 },
    { "\"/dev/qcel/0\"", "\"/dev/\\\\qcel\"", QCEL_MF_E_VALUE, 6 },
    { "\"64M\"", "\"64\"", QCEL_MF_E_VALUE, 10 },
    { "\"64M\"", "\"0M\"", QCEL_MF_E_VALUE, 10 },
    { "\"64M\"", "\"M\"", QCEL_MF_E_VALUE, 10 },
    { "\"64M\"", "\"18446744073709551615G\"", QCEL_MF_E_NUM, 10 },
    { "\"64M\"", "\"100G\"", QCEL_MF_E_VALUE, 10 },
    { "\"64M\"", "\"4K\"", QCEL_MF_OK, 0 },
    { "\"64M\"", "\"5K\"", QCEL_MF_E_VALUE, 10 },
    { "\"open-contexts\"", "\"loose\"", QCEL_MF_E_VALUE, 11 },
    { "2_000_000", "18446744073709551616", QCEL_MF_E_NUM, 13 },
    { "2_000_000", "0", QCEL_MF_E_VALUE, 13 },
    { "2_000_000", "0xffffffffffffffff", QCEL_MF_OK, 0 },
    { "queue_depth    = 1", "queue_depth    = 65", QCEL_MF_E_VALUE, 14 },
    { "200", "256", QCEL_MF_E_VALUE, 15 },
    { "[\"quiet\", \"balanced\", \"deadline-first\"]", "[\"a\", \"a\"]", QCEL_MF_E_LIST, 16 },
    { "[\"quiet\", \"balanced\", \"deadline-first\"]", "[\"Quiet\"]", QCEL_MF_E_VALUE, 16 },
    { "[\"quiet\", \"balanced\", \"deadline-first\"]", "[\"a\",\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\",\"i\"]", QCEL_MF_E_LIST, 16 },
    { "\"qcel_drv_t\"", "\"1bad\"", QCEL_MF_E_VALUE, 18 },
    { "abilities   = []", "abilities   = [\"mem_phys\", \"mem_phys\"]", QCEL_MF_E_LIST, 19 },
    { "abilities   = []", "abilities   = [\"mem_phys\", \"interrupt\"]", QCEL_MF_OK, 0 },
    { "[security]", "[security]\n[security]", QCEL_MF_E_SECTION, 18 },
    { "[security]", "[nope]", QCEL_MF_E_SECTION, 17 },
    { "[security]", "[security", QCEL_MF_E_SYNTAX, 17 },
    { "secpol_type = \"qcel_drv_t\"\n", "", QCEL_MF_E_MISSING, 0 },
    { "queue_depth    = 1\n", "", QCEL_MF_E_MISSING, 0 },
    { "pci  = \"0000:00:04.0\"", "pci  = \"0000:00:04.0\" \"x\"", QCEL_MF_E_SYNTAX, 3 },
    { "pci  = \"0000:00:04.0\"", "pci  = \"0000:00:04.0\"\r", QCEL_MF_E_CHAR, 3 },
    { "pci  = \"0000:00:04.0\"", "pci  = \"0000:00:04.0\" \xc3\xa9", QCEL_MF_E_CHAR, 3 },
    { "pci  = \"0000:00:04.0\"", "pci  = \"0000:00:04.0\" # \xc3\xa9", QCEL_MF_E_CHAR, 3 },
    { "pci  = \"0000:00:04.0\"", "pci \"0000:00:04.0\"", QCEL_MF_E_SYNTAX, 3 },
    { "pci  = \"0000:00:04.0\"", "PCI = \"0000:00:04.0\"", QCEL_MF_E_SYNTAX, 3 },
};

/* Serialise a manifest, parse it, compare. */
static uint64_t rs = 99;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

static void roundtrip(void)
{
    static const char *const mode_pool[] = { "quiet", "balanced", "max-throughput", "deadline-first", "a1", "b_2", "c", "d" };
    static const char *const abil_pool[] = { "mem_phys", "interrupt", "path_attach", "x", "Y9", "z_z", "q", "r", "s", "t", "u", "v", "w", "k", "l", "m" };
    unsigned round;
    for (round = 0; round < 20000; round++) {
        char buf[4096], *w = buf;
        qcel_manifest m, e;
        unsigned i, nb = 1 + (unsigned)(rnd() % 6), nm = (unsigned)(rnd() % 9), na = (unsigned)(rnd() % 17);
        unsigned a = (unsigned)(rnd() % 32), b = a + (unsigned)(rnd() % (32 - a));
        uint64_t win = ((rnd() % 1000) + 1) * 4096u, job = 1 + rnd() % 100000000u;
        int strict = (int)(rnd() & 1), accel = (int)(rnd() & 1);
        unsigned order[6] = { 0, 1, 2, 3, 4, 5 };

        for (i = 5; i > 0; i--) { unsigned k = (unsigned)(rnd() % (i + 1)), t = order[i]; order[i] = order[k]; order[k] = t; }
        memset(&e, 0, sizeof e);
        w += sprintf(w, "[device]\npci = \"%04x:%02x:%02x.%u\"\nbars = [", (unsigned)(rnd() & 0xffff), (unsigned)(rnd() & 0xff), (unsigned)(rnd() & 0xff), (unsigned)(rnd() % 8));
        for (i = 0; i < nb; i++) { w += sprintf(w, "%s%u", i ? ", " : "", order[i]); e.bars[i] = (uint8_t)order[i]; }
        e.n_bars = (uint8_t)nb;
        w += sprintf(w, "]\nirq = \"msi:%u-%u\"\npath = \"/dev/qcel/%u\"\n", a, b, (unsigned)(rnd() % 10));
        e.irq_first = (uint8_t)a; e.irq_count = (uint8_t)(b - a + 1);
        w += sprintf(w, "[dma]\npool = \"/memory/x\"\nwindow = \"%lluK\"\nconfine = \"%s\"\n", (unsigned long long)(win / 1024), strict ? "strict" : "open-contexts");
        e.dma_window = win; e.strict = (uint8_t)strict;
        if (accel) {
            w += sprintf(w, "[accel]\nmax_job_cycles = %llu\nqueue_depth = %u\nist_priority = %u\nallowed_modes = [", (unsigned long long)job, 1 + (unsigned)(rnd() % 64), 1 + (unsigned)(rnd() % 255));
            e.has_accel = 1; e.max_job_cycles = job;
            for (i = 0; i < nm; i++) w += sprintf(w, "%s\"%s\"", i ? "," : "", mode_pool[i]);
            w += sprintf(w, "]\n");
            e.n_modes = (uint8_t)nm;
        }
        w += sprintf(w, "[security]\nsecpol_type = \"t_%u\"\nabilities = [", (unsigned)(rnd() % 1000));
        for (i = 0; i < na; i++) w += sprintf(w, "%s\"%s\"", i ? ", " : "", abil_pool[i]);
        w += sprintf(w, "]\n");
        e.n_abilities = (uint8_t)na;
        CHECK((size_t)(w - buf) < sizeof buf);
        CHECK(qcel_manifest_parse(buf, (size_t)(w - buf), &m, NULL) == QCEL_MF_OK);
        CHECK(m.n_bars == nb && memcmp(m.bars, e.bars, nb) == 0);
        CHECK(m.irq_first == e.irq_first && m.irq_count == e.irq_count);
        CHECK(m.dma_window == win && m.strict == strict && m.has_accel == accel);
        CHECK(m.n_modes == e.n_modes && m.n_abilities == e.n_abilities && (!accel || m.max_job_cycles == job));
        for (i = 0; i < nm && accel; i++) CHECK(!strcmp(m.modes[i], mode_pool[i]));
        for (i = 0; i < na; i++) CHECK(!strcmp(m.abilities[i], abil_pool[i]));
    }
}

int main(void)
{
    unsigned i, line = 99;
    qcel_manifest m;
    char big[QCEL_MF_MAX_FILE + 2];

    { int r0 = qcel_manifest_parse(GOOD, sizeof GOOD - 1, &m, &line); if (r0) printf("good: %d line %u\n", r0, line); CHECK(r0 == 0 && line == 0); }
    CHECK(m.n_bars == 2 && m.bars[1] == 2 && m.irq_first == 0 && m.irq_count == 3);
    CHECK(m.dma_window == 64u << 20 && !m.strict && m.max_job_cycles == 2000000 && m.queue_depth == 1);
    CHECK(m.ist_priority == 200 && m.n_modes == 3 && !strcmp(m.modes[2], "deadline-first") && !strcmp(m.path, "/dev/qcel/0"));
    CHECK(!strcmp(m.secpol_type, "qcel_drv_t") && m.n_abilities == 0 && m.mode == 0660 && m.gid == 0 && m.f_nominal_hz == 1000000000ull && !m.has_controller_uid && !m.controller_type[0]);

    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        int rc = with(bad[i].from, bad[i].to, &line);
        if (rc != bad[i].code || (rc && line != bad[i].line)) {
            printf("FAIL case %u (%s): got %d line %u, want %d line %u\n", i, bad[i].to, rc, line, bad[i].code, bad[i].line);
            return 1;
        }
    }
    /* an accel section is optional */
    CHECK(parse("[device]\npci=\"1af4:1000\"\nbars=[0]\nirq=\"msi:0\"\npath=\"/a\"\n[dma]\npool=\"/b\"\nwindow=\"4K\"\nconfine=\"strict\"\n[security]\nsecpol_type=\"t\"\n", &line) == QCEL_MF_OK);
    {
        static const char none[] = "[device]\npci=\"1af4:1000\"\nbars=[0]\nirq=\"msi:0\"\npath=\"/a\"\n[dma]\npool=\"/b\"\nwindow=\"4K\"\nconfine=\"none\"\n[security]\nsecpol_type=\"t\"\n";
        qcel_manifest nm;
        CHECK(qcel_manifest_parse(none, sizeof none - 1, &nm, &line) == QCEL_MF_OK && nm.confine_none && !nm.strict);
    }
    CHECK(parse("pci = \"1af4:1000\"\n", &line) == QCEL_MF_E_SECTION && line == 1);
    CHECK(parse("", &line) == QCEL_MF_E_MISSING);
    /* NUL, size, line length, NULL args */
    CHECK(qcel_manifest_parse("[device]\n\0x", 11, &m, &line) == QCEL_MF_E_NUL && line == 2);
    memset(big, 'a', sizeof big);
    CHECK(qcel_manifest_parse(big, QCEL_MF_MAX_FILE + 1, &m, &line) == QCEL_MF_E_TOOBIG);
    CHECK(qcel_manifest_parse(big, QCEL_MF_MAX_LINE + 1, &m, &line) == QCEL_MF_E_LINE && line == 1);
    CHECK(qcel_manifest_parse(GOOD, 5, NULL, &line) == QCEL_MF_E_ARG);
    CHECK(qcel_manifest_parse(NULL, 5, &m, &line) == QCEL_MF_E_ARG);
    CHECK(qcel_manifest_parse(NULL, 0, &m, NULL) == QCEL_MF_E_MISSING);
    /* a failed parse leaves nothing behind */
    CHECK(parse("[device]\nbars=[1]\nfoo=1\n", &line) == QCEL_MF_E_KEY);
    roundtrip();
    printf("manifest: ok (%u invalid/edge cases, 20000 round trips)\n", (unsigned)(sizeof bad / sizeof bad[0]));
    return 0;
}
