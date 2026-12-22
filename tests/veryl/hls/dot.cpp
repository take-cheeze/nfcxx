#include <stdint.h>
extern "C" int32_t dot(const int16_t a[64], const int16_t b[64]) {
    int32_t sum = 0;
    for (int i = 0; i < 64; i++)
        sum += a[i] * b[i];
    return sum;
}
