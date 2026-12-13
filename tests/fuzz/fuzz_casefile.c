#include "../../core/casefile.h"
#include <stdlib.h>
#include <string.h>

/* The admission log is hostile input: whatever the bytes are, parsing answers, and anything accepted renders into a document that checks. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static qcel_cf_log log;
    static qcel_modefile mf;
    static char doc[QCEL_CF_MAX_OUT];
    unsigned line;
    qcel_cf_in in;
    int rc;

    rc = qcel_cf_parse_log((const char *)data, size, &log, &line);
    if (rc != 0) return 0;
    if (!mf.n_modes) (void)qcel_modes_defaults(&mf);
    in.modes = &mf; in.profiles = NULL; in.n_profiles = 0; in.profile_version = 1; in.log = &log;
    rc = qcel_cf_render(&in, doc, sizeof doc);
    if (rc > 0 && qcel_cf_check(doc, (size_t)rc) != 0) __builtin_trap();
    return 0;
}
