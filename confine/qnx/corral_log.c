#include "corral.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/slog2.h>

static slog2_buffer_t buf;
static char prefix[24] = "corral";

void corral_log_init(const char *set, const char *buffer, const char *pfx)
{
    slog2_buffer_set_config_t cfg = { 0 };
    cfg.num_buffers = 1;
    cfg.buffer_set_name = set;
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = buffer;
    cfg.buffer_config[0].num_pages = 64; /* a long run's log must outlive it */
    snprintf(prefix, sizeof prefix, "%s", pfx);
    if (slog2_register(&cfg, &buf, 0) != 0) buf = NULL;
}

void corral_vlog(int severity, const char *fmt, __builtin_va_list ap)
{
    char line[256];
    vsnprintf(line, sizeof line, fmt, ap);
    if (buf) slog2f(buf, 0, (uint8_t)severity, "%s", line);
    fprintf(stderr, "%s: %s\n", prefix, line);
}

void corral_log(int severity, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    corral_vlog(severity, fmt, ap);
    va_end(ap);
}
