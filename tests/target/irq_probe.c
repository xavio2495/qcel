/*
 * Which of these interrupt numbers can this process attach? Prints one "IRQ N: attached|refused (reason)" line per number and a
 * last line "ATTACHED a b c" (space separated, in the order given). Used to see what the policy type alone allows, and what the
 * qcel-confine launcher leaves of it.
 *   irq_probe N...
 *   irq_probe --narrow MODE LO HI N...   first narrows this process's own interrupt ability and locks it, then tries the numbers.
 *       MODE root | nonroot | both: allow only LO..HI in that ability domain (SUBRANGE|LOCK, as the launcher does for a child)
 *            deny-root | deny-nonroot | deny-both: deny the interrupt ability in that domain and lock it
 *       Prints "NARROW <mode> rc <n>" with the call's result first.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>

int main(int argc, char **argv)
{
    char list[256] = "";
    int i, first = 1;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 6 && !strcmp(argv[1], "--narrow")) {
        const char *m = argv[2];
        uint64_t lo = strtoull(argv[3], NULL, 10), hi = strtoull(argv[4], NULL, 10);
        unsigned doms = 0, aid = PROCMGR_AID_INTERRUPT;
        int deny = !strncmp(m, "deny-", 5), rc = 0;

        m += deny ? 5 : 0;
        if (!strcmp(m, "root") || !strcmp(m, "both")) doms |= PROCMGR_ADN_ROOT;
        if (!strcmp(m, "nonroot") || !strcmp(m, "both")) doms |= PROCMGR_ADN_NONROOT;
        if (!doms) { fprintf(stderr, "usage: irq_probe --narrow root|nonroot|both|deny-... LO HI N...\n"); return 2; }
        if (deny) rc = procmgr_ability(0, doms | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | aid, PROCMGR_AID_EOL);
        else rc = procmgr_ability(0, doms | PROCMGR_AOP_ALLOW | PROCMGR_AOP_SUBRANGE | PROCMGR_AOP_LOCK | aid, lo, hi, PROCMGR_AID_EOL);
        printf("NARROW %s rc %d\n", argv[2], rc);
        first = 5;
    }
    for (i = first == 5 ? 5 : 1; i < argc; i++) {
        char *end;
        long n = strtol(argv[i], &end, 10);
        int id;

        if (*end || n < 0 || n > 0x7fffffff) { fprintf(stderr, "usage: irq_probe N...\n"); return 2; }
        id = InterruptAttachThread((int)n, _NTO_INTR_FLAGS_TRK_MSK);
        if (id == -1) {
            printf("IRQ %ld: refused (%s)\n", n, strerror(errno));
        } else {
            char one[16];
            printf("IRQ %ld: attached\n", n);
            InterruptDetach(id);
            snprintf(one, sizeof one, "%s%ld", list[0] ? " " : "", n);
            if (strlen(list) + strlen(one) < sizeof list) strcat(list, one);
        }
    }
    printf("ATTACHED %s\n", list);
    return 0;
}
