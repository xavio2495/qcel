/*
 * G5: prints the calling client's own effective profile from /dev/qcel/profile. Run it as `on -T <type> g5_client`:
 * the daemon names the profile after the caller's security type, so a copy of this binary under another name, run as
 * the same type, prints the same profile.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
    char buf[1024];
    ssize_t n;
    int fd = open("/dev/qcel/profile", O_RDONLY);

    if (fd < 0) { fprintf(stderr, "g5_client: /dev/qcel/profile: %s\n", strerror(errno)); return 2; }
    while ((n = read(fd, buf, sizeof buf)) > 0) fwrite(buf, 1, (size_t)n, stdout);
    close(fd);
    return n < 0 ? 2 : 0;
}
