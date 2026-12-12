#include "plan.h"
#include <string.h>

#define PAGE 4096u

/* Abilities a driver may ask for beyond the derived set. Anything granting physical memory, port
   I/O, interrupts, identity changes or spawning is derived from the device or never granted. */
static const char *const extras_allowed[] = { "rsrcdbmgr" };

/* Needed by every driver, measured with secpolgenerate on qcel-server: loading shared objects
   (prot_exec, map_fixed), a resource-manager channel (public_channel), registering the path. */
static const char *const derived_named[] = { "pathspace", "prot_exec", "map_fixed", "public_channel" };

#define ECAM_SLOT (8u * 4096u)   /* libpci maps the config space of all 8 functions of the slot */

static int pow2(uint64_t v) { return v && !(v & (v - 1)); }

static int push(qcel_plan *p, uint8_t kind, uint64_t s, uint64_t e, const char *name)
{
    qcel_ability_op *o;
    if (p->n >= QCEL_PLAN_MAX_OPS) return QCEL_PLAN_E_FULL;
    o = &p->op[p->n++];
    o->kind = kind;
    o->start = s;
    o->end = e;
    if (name) {
        size_t l = strlen(name);
        if (l >= sizeof o->name) return QCEL_PLAN_E_ABILITY;
        memcpy(o->name, name, l + 1);
    }
    return QCEL_PLAN_OK;
}

static int has_name(const qcel_plan *p, const char *name)
{
    for (unsigned i = 0; i < p->n; i++)
        if (p->op[i].kind == QCEL_AB_NAMED && strcmp(p->op[i].name, name) == 0) return 1;
    return 0;
}

static int build(const qcel_manifest *m, const qcel_pci_facts *f, qcel_plan *p)
{
    int rc;
    unsigned i;

    for (i = 0; i < m->n_bars; i++) {
        unsigned b = m->bars[i];
        uint64_t base, size;
        if (b >= QCEL_MF_MAX_BARS || f->bar[b].size == 0) return QCEL_PLAN_E_BAR;
        base = f->bar[b].base;
        size = f->bar[b].size;
        /* A BAR smaller than a page would force granting the whole page, which may hold another
           device's registers; PCI BARs are size-aligned powers of two, so anything else is bogus. */
        if (!pow2(size) || size < PAGE || base == 0 || base % size || base > UINT64_MAX - (size - 1))
            return QCEL_PLAN_E_BARSHAPE;
        if ((rc = push(p, QCEL_AB_MEM_PHYS, base, base + (size - 1), NULL))) return rc;
    }

    if (m->irq_count) {
        unsigned first = m->irq_first, last = (unsigned)m->irq_first + m->irq_count - 1u;
        if (f->n_irq > QCEL_PLAN_MAX_IRQ || last >= f->n_irq) return QCEL_PLAN_E_IRQ;
        /* Merge consecutive system vectors into ranges; any gap starts a new grant. */
        for (i = first; i <= last;) {
            unsigned j = i;
            if (f->irq[i] < 0) return QCEL_PLAN_E_IRQ;
            while (j < last && f->irq[j + 1] >= 0 && f->irq[j] < INT32_MAX && f->irq[j + 1] == f->irq[j] + 1) j++;
            if (j < last && f->irq[j + 1] < 0) return QCEL_PLAN_E_IRQ;
            if ((rc = push(p, QCEL_AB_INTERRUPT, (uint64_t)f->irq[i], (uint64_t)f->irq[j], NULL))) return rc;
            i = j + 1;
        }
    }

    /* The PCI library reads the function's capabilities through ECAM: allow the slot's window. */
    {
        uint64_t off = ((uint64_t)f->bus << 20) | ((uint64_t)f->dev << 15), base;
        if (!f->ecam_base || f->ecam_base % (1u << 20) || f->dev > 31 || f->func > 7 ||
            f->ecam_base > UINT64_MAX - off - (ECAM_SLOT - 1))
            return QCEL_PLAN_E_ECAM;
        base = f->ecam_base + off;
        if ((rc = push(p, QCEL_AB_MEM_PHYS, base, base + (ECAM_SLOT - 1), NULL))) return rc;
    }

    /* The interrupt threads run at the manifest's IST priority; nothing above it. */
    if (m->has_accel) {
        if (m->ist_priority == 0 || m->ist_priority > 255) return QCEL_PLAN_E_ARG;
        if ((rc = push(p, QCEL_AB_PRIORITY, 0, m->ist_priority, NULL))) return rc;
    }

    /* pathspace is narrowed to the manifest path by secpol's allow_attach. */
    for (i = 0; i < sizeof derived_named / sizeof derived_named[0]; i++)
        if ((rc = push(p, QCEL_AB_NAMED, 0, 0, derived_named[i]))) return rc;

    /* Putting the device behind the IOMMU window needs the smmuman attach ability; confine = none does not. */
    if (!m->confine_none && (rc = push(p, QCEL_AB_NAMED, 0, 0, "smmu/attach"))) return rc;

    /* An accelerator driver imports client buffers: it locks them in memory, and maps them into the device's IOMMU context.
       Both were observed with secpolgenerate on a driver serving real clients; neither is needed by a driver that has no accelerator. */
    if (m->has_accel) {
        if ((rc = push(p, QCEL_AB_NAMED, 0, 0, "mem_lock"))) return rc;
        if (!m->confine_none && (rc = push(p, QCEL_AB_NAMED, 0, 0, "smmu/target"))) return rc;
    }

    for (i = 0; i < m->n_abilities; i++) {
        const char *a = m->abilities[i];
        unsigned k, ok = 0;
        for (k = 0; k < sizeof extras_allowed / sizeof extras_allowed[0]; k++)
            if (strcmp(a, extras_allowed[k]) == 0) ok = 1;
        if (!ok || has_name(p, a)) return QCEL_PLAN_E_ABILITY;
        if ((rc = push(p, QCEL_AB_NAMED, 0, 0, a))) return rc;
    }
    return QCEL_PLAN_OK;
}

int qcel_confine_plan(const qcel_manifest *m, const qcel_pci_facts *f, qcel_plan *out)
{
    int rc;
    if (!out) return QCEL_PLAN_E_ARG;
    memset(out, 0, sizeof *out);
    if (!m || !f) return QCEL_PLAN_E_ARG;
    rc = build(m, f, out);
    if (rc) memset(out, 0, sizeof *out);
    return rc;
}

/* Bounded appender: once anything fails to fit, every later append fails too. */
typedef struct { char *b; unsigned cap, len; int over; } sbuf;

static void put(sbuf *s, const char *t)
{
    size_t l = strlen(t);
    if (s->over || l >= s->cap - s->len) { s->over = 1; return; }
    memcpy(s->b + s->len, t, l + 1);
    s->len += (unsigned)l;
}

static void put_hex(sbuf *s, uint64_t v)
{
    char t[19];
    int i = 18;
    t[i] = 0;
    do { t[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v && i > 2);
    t[--i] = 'x';
    t[--i] = '0';
    put(s, t + i);
}

static void put_dec(sbuf *s, uint64_t v)
{
    char t[21];
    int i = 20;
    t[i] = 0;
    do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v && i > 0);
    put(s, t + i);
}

int qcel_secpol_render(const qcel_manifest *m, const qcel_plan *p, char *buf, unsigned cap)
{
    sbuf s;
    unsigned i;
    if (!m || !p || !buf || cap == 0) return -1;
    s.b = buf; s.cap = cap; s.len = 0; s.over = 0;
    buf[0] = 0;
    put(&s, "# Generated by qcel-confine from the driver manifest; regenerate rather than edit.\n");
    put(&s, "type "); put(&s, m->secpol_type); put(&s, ";\n\n");
    put(&s, "allow "); put(&s, m->secpol_type); put(&s, " self:ability {\n");
    for (i = 0; i < p->n; i++) {
        const qcel_ability_op *o = &p->op[i];
        put(&s, "    ");
        if (o->kind == QCEL_AB_MEM_PHYS) {
            put(&s, "mem_phys:"); put_hex(&s, o->start); put(&s, "-"); put_hex(&s, o->end);
        } else if (o->kind == QCEL_AB_INTERRUPT) {
            put(&s, "interrupt:"); put_dec(&s, o->start);
            if (o->end != o->start) { put(&s, "-"); put_dec(&s, o->end); }
        } else if (o->kind == QCEL_AB_PRIORITY) {
            put(&s, "priority:"); put_dec(&s, o->start); put(&s, "-"); put_dec(&s, o->end);
        } else {
            put(&s, o->name);
        }
        put(&s, "\n");
    }
    /* The driver logs and talks to the PCI server; these are the image's type names for them. */
    put(&s, "    channel_connect:slogger_t,pci_server_t");
    if (!m->confine_none) put(&s, ",smmuman_t");   /* the IOMMU manager, reached to build the window */
    put(&s, "\n");
    put(&s, "};\n\n");
    put(&s, "allow_attach "); put(&s, m->secpol_type); put(&s, " {\n    ");
    put(&s, m->path); put(&s, "\n};\n");
    if (s.over) { buf[0] = 0; return -1; }
    return (int)s.len;
}
