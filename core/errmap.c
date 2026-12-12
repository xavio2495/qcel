#include "errmap.h"
#include "validator.h"
#include <errno.h>

static const struct { int code, err; } map[] = {
    { QCEL_E_INVAL, EINVAL }, { QCEL_E_PERM, EPERM }, { QCEL_E_RANGE, ERANGE },
    { QCEL_E_DIMS, EINVAL },  { QCEL_E_2BIG, E2BIG }, { QCEL_E_NOSPC, ENOSPC },
    { QCEL_E_EXIST, EEXIST }, { QCEL_E_UNSCHED, EAGAIN }
};

int qcel_err_to_errno(int code)
{
    unsigned i;
    if (code == QCEL_OK) return 0;
    for (i = 0; i < sizeof map / sizeof map[0]; i++)
        if (map[i].code == code) return map[i].err;
    return EIO;
}
