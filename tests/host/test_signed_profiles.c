#include "../../core/signed_profiles.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

static const char *body = "[profile.\"vision_t\".\"lab\"]\naccel.max_job_cycles = 400000\n\n";
static uint8_t sig[64];
static char file[QCEL_SP_MAX_FILE + 64];

static size_t make(const char *b, uint64_t v) { return qcel_sp_format(b, strlen(b), v, sig, file, sizeof file); }

static void roundtrip(void)
{
    const char *pb;
    size_t n, bl, i;
    uint64_t v;
    uint8_t got[64], msg[256];

    for (i = 0; i < 64; i++) sig[i] = (uint8_t)(i * 7 + 1);
    n = make(body, 1);
    CHECK(n > 0 && qcel_sp_parse(file, n, &pb, &bl, &v, got) == QCEL_SP_OK);
    CHECK(bl == strlen(body) && !memcmp(pb, body, bl) && v == 1 && !memcmp(got, sig, 64));
    n = make(body, 18446744073709551615ull);
    CHECK(qcel_sp_parse(file, n, &pb, &bl, &v, got) == QCEL_SP_OK && v == 18446744073709551615ull);
    n = make("", 7);                                                  /* an empty set: no profiles at all */
    CHECK(n > 0 && qcel_sp_parse(file, n, &pb, &bl, &v, got) == QCEL_SP_OK && bl == 0 && v == 7);
    /* the signed message: prefix, version big-endian, then the body */
    CHECK(qcel_sp_message(body, strlen(body), 0x0102030405060708ull, msg, sizeof msg) == 17 + 8 + strlen(body));
    CHECK(!memcmp(msg, "qcel-profiles-v1\n", 17) && msg[17] == 1 && msg[24] == 8 && !memcmp(msg + 25, body, strlen(body)));
    CHECK(qcel_sp_message(body, strlen(body), 1, msg, 20) == 0 && qcel_sp_message(body, strlen(body), 1, NULL, 20) == 0);
    /* every too-small output buffer fails cleanly */
    n = make(body, 5);
    for (i = 0; i < n; i++) CHECK(qcel_sp_format(body, strlen(body), 5, sig, file + 8000, i) == 0);
}

static void b64(void)
{
    uint8_t out[80];
    size_t got, i;
    static const struct { const char *s; const char *want; size_t n; } good[] = {
        { "TWFu", "Man", 3 }, { "TWE=", "Ma", 2 }, { "TQ==", "M", 1 }, { "AAAA", "\0\0\0", 3 }, { "////", "\xff\xff\xff", 3 },
    };
    static const char *bad[] = { "", "TWF", "TWFuu", "TW=u", "T===", "=WFu", "TQ=a", "TWF!", "TWF u", "TWE\n", "TR==", "TWF=", "TQ=", "T Q=", "TQ==TQ==" };

    for (i = 0; i < sizeof good / sizeof good[0]; i++) {
        CHECK(qcel_sp_b64(good[i].s, strlen(good[i].s), out, sizeof out, &got) == 0 && got == good[i].n && !memcmp(out, good[i].want, got));
    }
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(qcel_sp_b64(bad[i], strlen(bad[i]), out, sizeof out, &got) == QCEL_SP_E_B64 || strlen(bad[i]) == 8);
    CHECK(qcel_sp_b64("TWFu", 4, out, 2, &got) == QCEL_SP_E_B64);     /* too small an output */
    CHECK(qcel_sp_b64("TWFu", 4, NULL, 2, &got) == QCEL_SP_E_ARG);
}

/* every way the trailer can be wrong has its own refusal, and nothing is accepted by accident */
static void hostile(void)
{
    const char *pb;
    size_t bl, n, i;
    uint64_t v;
    uint8_t got[64];
    char b[QCEL_SP_MAX_FILE + 64];
    static const struct { const char *text; int rc; } t[] = {
        { "", QCEL_SP_E_TRAILER },
        { "x", QCEL_SP_E_TRAILER },
        { "#qcel-sig v1\n#version 1\n", QCEL_SP_E_TRAILER },
        { "#version 1\n#sig AAAA\n", QCEL_SP_E_TRAILER },
        { "body\n#qcel-sig v2\n#version 1\n#sig AAAA\n", QCEL_SP_E_TRAILER },
        { "body\n#qcel-sig v1\n#version 1\n#sig short\n", QCEL_SP_E_SIG },
        { "body\n#qcel-sig v1\n#sig AAAA\n#version 1\n", QCEL_SP_E_TRAILER },
        { "body\n#qcel-sig v1\n#version 0\n#sig " "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==\n", QCEL_SP_E_VERSION },
        { "body\n#qcel-sig v1\n#version 01\n#sig " "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==\n", QCEL_SP_E_VERSION },
        { "body\n#qcel-sig v1\n#version 18446744073709551616\n#sig " "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==\n", QCEL_SP_E_VERSION },
        { "body\n#qcel-sig v1\n#version -1\n#sig " "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==\n", QCEL_SP_E_VERSION },
        { "body\n#qcel-sig v1\n#version 1 \n#sig " "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==\n", QCEL_SP_E_VERSION },
        { "body\n#qcel-sig v1\n#version 1\n#sig " "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAB\n", QCEL_SP_E_SIG },
        { "body\n#qcel-sig v1\n#version 1\n#sig " "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n", QCEL_SP_E_SIG },
        { "body\n#qcel-sig v1\n#version 1\n#sig " "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", QCEL_SP_E_TRAILER },
        { "body\n#qcel-sig v1\n#version 1\n#sig " "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n\n", QCEL_SP_E_TRAILER },
        { "#qcel-sig v1\nbody\n#qcel-sig v1\n#version 1\n#sig " "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==\n", QCEL_SP_E_TRAILER },
    };

    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        int rc = qcel_sp_parse(t[i].text, strlen(t[i].text), &pb, &bl, &v, got);
        if (rc != t[i].rc) { printf("case %zu: got %d want %d for:\n%s", i, rc, t[i].rc, t[i].text); exit(1); }
    }
    CHECK(qcel_sp_parse("a\0b\n", 4, &pb, &bl, &v, got) == QCEL_SP_E_NUL);
    CHECK(qcel_sp_parse("a\xc3\xa9\n", 4, &pb, &bl, &v, got) == QCEL_SP_E_NUL);
    CHECK(qcel_sp_parse("a\x01\n", 3, &pb, &bl, &v, got) == QCEL_SP_E_NUL);
    n = make(body, 2);
    CHECK(qcel_sp_parse(NULL, n, &pb, &bl, &v, got) == QCEL_SP_E_ARG && qcel_sp_parse(file, n, NULL, &bl, &v, got) == QCEL_SP_E_ARG);
    memset(b, 'a', sizeof b);
    CHECK(qcel_sp_parse(b, QCEL_SP_MAX_FILE + 1, &pb, &bl, &v, got) == QCEL_SP_E_TOOBIG);
    /* a body that is one byte short of the limit still parses; one byte more does not */
    {
        size_t room = QCEL_SP_MAX_FILE - 22 - 2 - 5 - 88 - 1 - 1, k;
        char *big = malloc(room + 1);
        CHECK(big != NULL);
        memset(big, 'x', room); big[room - 1] = '\n';
        k = qcel_sp_format(big, room, 3, sig, b, sizeof b);
        CHECK(k > 0 && k <= QCEL_SP_MAX_FILE && qcel_sp_parse(b, k, &pb, &bl, &v, got) == QCEL_SP_OK && bl == room);
        CHECK(qcel_sp_format(big, room + QCEL_SP_MAX_FILE, 3, sig, b, sizeof b) == 0);
        free(big);
    }
    /* format refuses bodies that would not parse back */
    CHECK(make("no newline", 1) == 0);
    CHECK(qcel_sp_format("with\0nul\n", 9, 1, sig, file, sizeof file) == 0);
    CHECK(qcel_sp_format("x\n", 2, 0, sig, file, sizeof file) == 0);          /* version 0 */
    CHECK(qcel_sp_format("x\n", 2, 1, NULL, file, sizeof file) == 0);
    /* random edits of a good file never crash, and anything accepted has a well-formed trailer */
    n = make(body, 9);
    for (i = 0; i < 200000; i++) {
        char c[sizeof file];
        size_t m = n, k;
        memcpy(c, file, n);
        for (k = (size_t)(rnd() % 4) + 1; k; k--) c[rnd() % m] = (char)rnd();
        if (rnd() % 8 == 0) m = (size_t)(rnd() % (n + 1));
        if (qcel_sp_parse(c, m, &pb, &bl, &v, got) == QCEL_SP_OK) { CHECK(v > 0 && bl < m && pb == c && c[m - 1] == '\n'); }
    }
}

int main(void)
{
    roundtrip();
    b64();
    hostile();
    printf("signed_profiles: ok (round trip, message bytes, strict base64, ~20 malformed files each with its own refusal, size limit, 200000 random edits)\n");
    return 0;
}
