#ifndef QCEL_ERRMAP_H
#define QCEL_ERRMAP_H

/* errno value for a QCEL_E_* result from the validator or scheduler code;
   0 for QCEL_OK, EIO for anything unknown. */
int qcel_err_to_errno(int code);

#endif
