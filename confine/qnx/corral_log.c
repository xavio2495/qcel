#include "corral.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/slog2.h>
#include <secpol/secpol.h>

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
    {   /* what the process runs as: the one fact that says whether a launcher gave it its own type */
        uint32_t id = secpol_type_id();
        const char *name = id != SECPOL_INVALID_TYPE ? secpol_get_type_name(NULL, id) : NULL;
        corral_log(SLOG2_INFO, "security type id: %u (%s)", (unsigned)id, name ? name : "name not known here");
    }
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
