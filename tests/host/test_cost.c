#include "../../core/cost.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

int main(void)
{
    qcel_cost_params p = { 4, 8, 100, 1000, 2, 0, 0, 0 };
    qcel_job g = { QCEL_OP_GEMM, 10, 10, 10, { 4, 5, 6 } };
    qcel_job c = { QCEL_OP_CONV, 0, 0, 0, { 6, 6, 2, 3, 3, 1 } };
    qcel_job r = { QCEL_OP_RELU, 10, 0, 10, { 0 } };
    uint64_t big;

    /* GEMM compute bound: macs 120/4=30; dma 30/8=4 */
    CHECK(qcel_estimate_cycles(&p, &g) == 130);
    /* CONV: out 4x4, 16*3*2*9=864 macs -> 216 */
    CHECK(qcel_estimate_cycles(&p, &c) == 316);
    /* RELU dma bound: 20 bytes -> 3 */
    CHECK(qcel_estimate_cycles(&p, &r) == 103);
    /* spill: ws 2000, over by 1000, *2 = 2000, dma 4000 -> 500 */
    r.in_len = 1000; r.out_len = 1000;
    CHECK(qcel_estimate_cycles(&p, &r) == 600);
    /* refusals */
    c.d[5] = 0; CHECK(qcel_estimate_cycles(&p, &c) == QCEL_CYCLES_INVALID);
    c.d[5] = 1; c.d[4] = 7; CHECK(qcel_estimate_cycles(&p, &c) == QCEL_CYCLES_INVALID);
    g.op = 9; CHECK(qcel_estimate_cycles(&p, &g) == QCEL_CYCLES_INVALID);
    g.op = QCEL_OP_GEMM; g.d[0] = g.d[1] = g.d[2] = 0xffffffffu;
    big = qcel_estimate_cycles(&p, &g); CHECK(big == QCEL_CYCLES_INVALID);
    p.macs_per_cycle = 0; CHECK(qcel_estimate_cycles(&p, &r) == QCEL_CYCLES_INVALID);
    CHECK(qcel_estimate_cycles(NULL, &r) == QCEL_CYCLES_INVALID);
    CHECK(qcel_estimate_cycles(&p, NULL) == QCEL_CYCLES_INVALID);
    printf("cost: ok\n");
    return 0;
}
