// A branch and stores: clip each element to [-limit, limit] and count the clipped ones.
#include <stdint.h>
extern "C" int32_t clip(int32_t x[64], int32_t limit) {
    int32_t clipped = 0;
    for (int i = 0; i < 64; i++) {
        if (x[i] > limit) { x[i] = limit; clipped++; }
        else if (x[i] < -limit) { x[i] = -limit; clipped++; }
    }
    return clipped;
}
