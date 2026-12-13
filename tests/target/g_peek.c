/*
 * Can this process look inside other processes? Used with `on -T qcel_modes_t` to show that the daemon has no way into
 * another process (it finds processes by name and owner and schedules them, nothing more).
 *   g_peek hold          run until killed (started as another user)
 *   g_peek denied UID    exit 0 only if some process owned by UID exists and none of them can be inspected through
 *                        /proc/<pid>/as (the process-debug interface)
 */
#include <dirent.h>
#include <devctl.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/procfs.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    DIR *d;
    struct dirent *e;
    unsigned found = 0, inspected = 0;
    uid_t uid;

    if (argc == 2 && !strcmp(argv[1], "hold")) { for (;;) pause(); }
    if (argc != 3 || strcmp(argv[1], "denied")) { fprintf(stderr, "usage: g_peek hold | denied UID\n"); return 2; }
    uid = (uid_t)strtoul(argv[2], NULL, 10);
    d = opendir("/proc");
    if (!d) return 2;
    while ((e = readdir(d)) != NULL) {
        char path[64];
        struct { procfs_debuginfo info; char buff[256]; } dbg;
        struct stat st;
        int fd;
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%s", e->d_name);
        if (stat(path, &st) != 0 || st.st_uid != uid || atoi(e->d_name) == (int)getpid()) continue;
        found++;
        snprintf(path, sizeof path, "/proc/%s/as", e->d_name);
        fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        memset(&dbg, 0, sizeof dbg);
        if (devctl(fd, DCMD_PROC_MAPDEBUG_BASE, &dbg, sizeof dbg, NULL) == 0) inspected++;
        close(fd);
    }
    closedir(d);
    printf("PEEK uid %u: %u process(es), %u could be inspected\n", (unsigned)uid, found, inspected);
    return !(found && !inspected);
}
