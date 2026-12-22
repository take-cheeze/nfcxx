// An 8x8 matrix product in row-major order.
#include <stdint.h>
extern "C" void matmul(const int16_t a[64], const int16_t b[64], int32_t c[64]) {
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 8; j++) {
            int32_t acc = 0;
            for (int k = 0; k < 8; k++)
                acc += a[i * 8 + k] * b[k * 8 + j];
            c[i * 8 + j] = acc;
        }
}
