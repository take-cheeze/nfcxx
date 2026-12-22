// What a scheduler can get wrong: an address that depends on a load, a read after a write to the same memory, and a
// nested loop.
#include <stdint.h>
extern "C" int32_t mix(int32_t x[64], const int32_t idx[64]) {
    int32_t sum = 0;
    for (int i = 0; i < 64; i++)
        sum += x[idx[i] & 63];
    for (int r = 0; r < 3; r++)
        for (int i = 1; i < 64; i++) {
            x[i] += x[i - 1];
            sum ^= x[i];
        }
    return sum;
}
