/*
 * Which of these interrupt numbers can this process attach? Prints one "IRQ N: attached|refused (reason)" line per number and a
 * last line "ATTACHED a b c" (space separated, in the order given). Used to see what the policy type alone allows, and what the
 * qcel-confine launcher leaves of it.   irq_probe N...
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>

int main(int argc, char **argv)
{
    char list[256] = "";
    int i;

    setvbuf(stdout, NULL, _IOLBF, 0);
    for (i = 1; i < argc; i++) {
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
