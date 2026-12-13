/* QNX has no <endian.h>. farmhash includes it to find the byte order; this build targets x86_64, which is little-endian. */
#ifndef QCEL_SHIM_ENDIAN_H
#define QCEL_SHIM_ENDIAN_H
#if !defined(__x86_64__)
#error "this endian.h shim only describes x86_64"
#endif
#define LITTLE_ENDIAN 1234
#define BIG_ENDIAN 4321
#define BYTE_ORDER LITTLE_ENDIAN
#endif
