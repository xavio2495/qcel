#include "../../core/errmap.h"
#include "../../core/validator.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

int main(void)
{
    int c;
    CHECK(qcel_err_to_errno(QCEL_OK) == 0);
    CHECK(qcel_err_to_errno(QCEL_E_PERM) == EPERM && qcel_err_to_errno(QCEL_E_2BIG) == E2BIG);
    CHECK(qcel_err_to_errno(QCEL_E_UNSCHED) == EAGAIN && qcel_err_to_errno(QCEL_E_DIMS) == EINVAL);
    /* every defined code maps to a non-zero errno; anything else is EIO */
    for (c = QCEL_E_UNSCHED; c < 0; c++) CHECK(qcel_err_to_errno(c) != 0 && qcel_err_to_errno(c) != EIO);
    CHECK(qcel_err_to_errno(-9) == EIO && qcel_err_to_errno(7) == EIO && qcel_err_to_errno(-2147483647 - 1) == EIO);
    printf("errmap: ok\n");
    return 0;
}
