// Loop nests for flattening: two that may not become one pipeline, which the generator has to see, and one that does with
// several loads from one memory after the inner loop.
#include <stdint.h>
// The inner loop does not run when i is 0.
extern "C" void prefix(const int32_t a[64], int32_t y[64]) {
    for (int i = 0; i < 16; i++) {
        int32_t acc = 0;
        for (int k = 0; k < i; k++)
            acc += a[k] * (k + 1);
        y[i] = acc;
    }
}
// What follows the inner loop stores to the memory that loop reads, into the row it reads next.
extern "C" void rowsum(int32_t a[64]) {
    for (int i = 0; i < 8; i++) {
        int32_t acc = 0;
        for (int k = 1; k < 8; k++)
            acc += a[i * 8 + k];
        a[(i * 8 + 9) & 63] = acc;
    }
}
// A binary search for each sum, the way scripts/onnx-veryl.rb requantizes (--unroll=8 writes its 6 steps out).
extern "C" void rank(const int16_t a[64], const int32_t t[64], int32_t y[64]) {
    for (int j = 0; j < 4; j++) {
        int32_t acc = 0;
        for (int k = 0; k < 16; k++) // more than --unroll
            acc += a[j * 16 + k];
        int32_t u = 0;
        for (int step = 32; step > 0; step >>= 1)
            if (acc >= t[u + step]) u += step;
        y[j] = u;
    }
}
// As rank, with fewer iterations before the search than it has steps: the pipeline waits in idle iterations. The steps
// are written out, as --unroll would write out the sum's loop too.
extern "C" void brief(const int16_t a[64], const int32_t t[64], int32_t y[64]) {
    for (int j = 0; j < 32; j++) {
        int32_t acc = 0;
        for (int k = 0; k < 2; k++)
            acc += a[j * 2 + k];
        int32_t u = 0;
        if (acc >= t[u + 32]) u += 32;
        if (acc >= t[u + 16]) u += 16;
        if (acc >= t[u + 8]) u += 8;
        if (acc >= t[u + 4]) u += 4;
        if (acc >= t[u + 2]) u += 2;
        if (acc >= t[u + 1]) u += 1;
        y[j] = u;
    }
}
