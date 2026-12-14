#ifndef QCEL_TEST_CHECK_H
#define QCEL_TEST_CHECK_H
#include <stdio.h>
#include <stdlib.h>

/* A failed check prints where and what, and ends the test with status 1. */
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

#endif
