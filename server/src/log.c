#include "hw.h"
#include <stdarg.h>
#include <stdio.h>
#include <sys/slog2.h>

static slog2_buffer_t buf;

void qcel_log_init(void)
{
    slog2_buffer_set_config_t cfg = { 0 };
    cfg.num_buffers = 1;
    cfg.buffer_set_name = "qcel";
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = "server";
    cfg.buffer_config[0].num_pages = 64; /* the admission log must outlive a long run */
    if (slog2_register(&cfg, &buf, 0) != 0) buf = NULL;
}

void qcel_log(int severity, const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (buf) slog2f(buf, 0, (uint8_t)severity, "%s", line);
    fprintf(stderr, "qcel: %s\n", line);
}
