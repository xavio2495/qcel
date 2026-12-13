#include "../../confine/manifest.h"
#include "../../confine/plan.h"
#include "../../confine/sha256.h"
#include "../../confine/stamp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }

static const char mf_text[] =
    "[device]\npci = \"1234:11e8\"\nbars = [0]\nirq = \"msi:0-0\"\npath = \"/dev/edu0\"\n"
    "[dma]\npool = \"/memory/below4G\"\nwindow = \"4K\"\nconfine = \"open-contexts\"\n"
    "[security]\nsecpol_type = \"edu_drv_t\"\nstamp = \"/etc/edu.stamp\"\n";

static qcel_manifest M;
static qcel_pci_facts F;

static void facts(unsigned irq)
{
    memset(&F, 0, sizeof F);
    F.bar[0].base = 0xfea00000u; F.bar[0].size = 0x100000;
    F.irq[0] = (int32_t)irq; F.n_irq = 1;
    F.ecam_base = 0xb0000000u; F.bus = 0; F.dev = 3; F.func = 0;
}

static int stamp_for(unsigned irq, char *buf, size_t cap)
{
    qcel_plan p;
    facts(irq);
    CHECK(qcel_confine_plan(&M, &F, &p) == QCEL_PLAN_OK);
    return qcel_stamp_render(&M, &p, buf, cap);
}

static void sha(void)
{
    char h[65];
    qcel_sha256_hex("", 0, h);
    CHECK(!strcmp(h, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    qcel_sha256_hex("abc", 3, h);
    CHECK(!strcmp(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    qcel_sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, h);       /* the two-block case */
    CHECK(!strcmp(h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    {   char big[1000];                                                                         /* length edges around 55, 56, 64 */
        memset(big, 'a', sizeof big);
        static const struct { unsigned n; const char *h; } kat[] = {   /* the padding boundaries; expected values from sha256sum */
            { 55, "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318" },
            { 56, "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a" },
            { 63, "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34" },
            { 64, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb" },
            { 65, "635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0" } };
        unsigned i;
        char *mil = malloc(1000000);
        for (i = 0; i < sizeof kat / sizeof kat[0]; i++) { qcel_sha256_hex(big, kat[i].n, h); CHECK(!strcmp(h, kat[i].h)); }
        CHECK(mil != NULL);
        if (mil) { memset(mil, 'a', 1000000); qcel_sha256_hex(mil, 1000000, h); CHECK(!strcmp(h, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0")); free(mil); }
        qcel_sha256_hex(big, 1000, h);
        CHECK(!strcmp(h, "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3"));
    }
}

static void stamps(void)
{
    char live[QCEL_STAMP_MAX + 1], other[QCEL_STAMP_MAX + 1], bad[QCEL_STAMP_MAX + 8];
    int n = stamp_for(258, live, sizeof live), n2 = stamp_for(262, other, sizeof other);
    size_t i, len = (size_t)n;
    unsigned it, accepted = 0;
    qcel_plan p;

    CHECK(n > 100 && n2 == n && strlen(live) == len && strcmp(live, other) != 0);
    CHECK(strstr(live, "interrupt 258 258\n") && strstr(live, "device 1234:11e8\n") && strstr(live, "type edu_drv_t\n"));
    CHECK(qcel_stamp_check(live, len, live) == QCEL_STAMP_OK);
    CHECK(stamp_for(258, bad, sizeof bad) == n && !strcmp(bad, live));                          /* deterministic */
    CHECK(qcel_stamp_check(other, (size_t)n2, live) == QCEL_STAMP_E_MISMATCH);                    /* well-formed, other facts */
    /* a render needs room; too little is an error and never a truncated stamp */
    facts(258); CHECK(qcel_confine_plan(&M, &F, &p) == QCEL_PLAN_OK);
    CHECK(qcel_stamp_render(&M, &p, bad, len) == QCEL_STAMP_E_FULL && qcel_stamp_render(&M, &p, bad, len + 1) == (int)len);
    /* every single-byte change, every truncation, anything appended: refused */
    for (i = 0; i < len; i++) {
        memcpy(bad, live, len); bad[i] ^= 1;
        CHECK(qcel_stamp_check(bad, len, live) != QCEL_STAMP_OK);
        memcpy(bad, live, len); bad[i] = (char)(bad[i] == 'a' ? 'b' : 'a');
        CHECK(qcel_stamp_check(bad, len, live) != QCEL_STAMP_OK || bad[i] == live[i]);
    }
    for (i = 0; i < len; i++) CHECK(qcel_stamp_check(live, i, live) != QCEL_STAMP_OK);
    memcpy(bad, live, len); bad[len] = '\n'; CHECK(qcel_stamp_check(bad, len + 1, live) != QCEL_STAMP_OK);
    memcpy(bad, live, len); memcpy(bad + len, "digest 00\n", 10); CHECK(qcel_stamp_check(bad, len + 10, live) != QCEL_STAMP_OK);
    /* a lie that keeps the digest line of the other facts: the digest catches it */
    memcpy(bad, other, (size_t)n2); CHECK(qcel_stamp_check(bad, (size_t)n2, live) == QCEL_STAMP_E_MISMATCH);
    {   char *at;
        memcpy(bad, other, (size_t)n2);
        at = strstr(bad, "interrupt 262 262"); CHECK(at != NULL);
        memcpy(at, "interrupt 258 258", 17);                                                      /* edited to match the live facts, digest stale */
        CHECK(qcel_stamp_check(bad, (size_t)n2, live) == QCEL_STAMP_E_DIGEST);
    }
    /* hostile content */
    CHECK(qcel_stamp_check("", 0, live) == QCEL_STAMP_E_FORMAT);
    CHECK(qcel_stamp_check(NULL, 4, live) == QCEL_STAMP_E_ARG && qcel_stamp_check(live, len, NULL) == QCEL_STAMP_E_ARG);
    memcpy(bad, live, len); bad[5] = '\0'; CHECK(qcel_stamp_check(bad, len, live) == QCEL_STAMP_E_FORMAT);
    memcpy(bad, live, len); bad[20] = (char)0xff; CHECK(qcel_stamp_check(bad, len, live) == QCEL_STAMP_E_FORMAT);
    memcpy(bad, live, len); bad[20] = '\t'; CHECK(qcel_stamp_check(bad, len, live) == QCEL_STAMP_E_FORMAT);
    memset(bad, 'x', sizeof bad); CHECK(qcel_stamp_check(bad, QCEL_STAMP_MAX + 1, live) == QCEL_STAMP_E_TOOBIG);
    memcpy(bad, "qcel-stamp v1\n", 14); memset(bad + 14, 'x', 300); bad[314] = '\n'; CHECK(qcel_stamp_check(bad, 315, live) == QCEL_STAMP_E_FORMAT);     /* an overlong line */
    {   size_t k = 14, l;                                                                         /* too many lines */
        memcpy(bad, "qcel-stamp v1\n", 14);
        for (l = 0; l < 100 && k + 3 < sizeof bad; l++) { bad[k++] = 'a'; bad[k++] = '\n'; }
        CHECK(qcel_stamp_check(bad, k, live) == QCEL_STAMP_E_FORMAT);
    }
    /* random edits: nothing but the unedited stamp is ever accepted */
    for (it = 0; it < 200000; it++) {
        size_t m = len, k;
        memcpy(bad, live, len);
        for (k = rnd() % 4 + 1; k; k--) bad[rnd() % len] = (char)rnd();
        if (rnd() % 8 == 0) m = rnd() % (len + 1);
        if (qcel_stamp_check(bad, m, live) == QCEL_STAMP_OK) { CHECK(m == len && !memcmp(bad, live, len)); accepted++; }
    }
    CHECK(accepted < 200000);
}

static void manifest_key(void)
{
    qcel_manifest m;
    unsigned line = 0;
    static const char *const bad[] = { "stamp = \"etc/edu.stamp\"", "stamp = \"/etc/../edu.stamp\"", "stamp = \"/etc/edu.stamp\"\nstamp = \"/etc/edu.stamp\"", "stamp = 5" };
    unsigned i;
    char t[1024];

    CHECK(qcel_manifest_parse(mf_text, strlen(mf_text), &m, &line) == QCEL_MF_OK && !strcmp(m.stamp, "/etc/edu.stamp"));
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char *at;
        snprintf(t, sizeof t, "%s", mf_text);
        at = strstr(t, "stamp = \"/etc/edu.stamp\"");
        CHECK(at != NULL);
        snprintf(at, sizeof t - (size_t)(at - t), "%s\n", bad[i]);
        CHECK(qcel_manifest_parse(t, strlen(t), &m, &line) != QCEL_MF_OK);
    }
    {   const char *no = "[device]\npci = \"1234:11e8\"\nbars = [0]\nirq = \"msi:0-0\"\npath = \"/dev/edu0\"\n[dma]\npool = \"/memory/below4G\"\nwindow = \"4K\"\nconfine = \"open-contexts\"\n[security]\nsecpol_type = \"edu_drv_t\"\n";
        CHECK(qcel_manifest_parse(no, strlen(no), &m, &line) == QCEL_MF_OK && m.stamp[0] == '\0');
    }
}

int main(void)
{
    unsigned line = 0;
    CHECK(qcel_manifest_parse(mf_text, strlen(mf_text), &M, &line) == QCEL_MF_OK);
    sha();
    stamps();
    manifest_key();
    printf("stamp: ok (SHA-256 vectors, every byte flipped, every truncation, appended text, hostile content, 200000 random edits, the manifest key)\n");
    return 0;
}
