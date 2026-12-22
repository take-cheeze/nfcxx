// A 16-tap FIR filter over 64 samples, with the samples before the first taken as zero.
#include <stdint.h>
extern "C" void fir(const int16_t x[64], const int16_t h[64], int32_t y[64]) {
    for (int n = 0; n < 64; n++) {
        int32_t acc = 0;
        for (int k = 0; k < 16 && k <= n; k++)
            acc += h[k] * x[n - k];
        y[n] = acc;
    }
}
