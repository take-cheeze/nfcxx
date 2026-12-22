// Several elements of an array in one cycle (--lanes and --unroll): the inner loops over `l` are written out.
#include <stdint.h>
// 8x8 matrix by vector, four products a cycle.
extern "C" void matvec(const int16_t a[64], const int16_t x[8], int32_t y[8]) {
    for (int i = 0; i < 8; i++) {
        int32_t acc = 0;
        for (int k = 0; k < 8; k += 4)
            for (int l = 0; l < 4; l++)
                acc += a[i * 8 + k + l] * x[k + l];
        y[i] = acc;
    }
}
// Whole rows stored.
extern "C" void axpy(const int16_t a[64], const int16_t x[64], int16_t y[64], int32_t s) {
    for (int i = 0; i < 64; i += 4)
        for (int l = 0; l < 4; l++)
            y[i + l] = a[i + l] * s + x[i + l];
}
// Two neighbours, in one row only if `off` is not 2 (or 6, ...): o_error otherwise.
extern "C" int32_t pairs(const int16_t a[64], int16_t y[64], int32_t off) {
    int32_t sum = 0;
    for (int i = 0; i < 56; i += 4) {
        int32_t v = a[off + i + 1] - a[off + i + 2];
        y[63 - i] = v;
        sum += v * i;
    }
    return sum;
}
