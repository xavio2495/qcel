#ifndef QCEL_CONFINE_SHA256_H
#define QCEL_CONFINE_SHA256_H

#include <stddef.h>
#include <stdint.h>

/* SHA-256 of a buffer, as 32 bytes and as 64 lowercase hex characters plus a NUL. Plain C, no library. */
void qcel_sha256(const void *data, size_t len, uint8_t out[32]);
void qcel_sha256_hex(const void *data, size_t len, char out[65]);

#endif
