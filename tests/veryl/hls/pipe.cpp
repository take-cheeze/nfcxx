// What a pipeline can get wrong: a load whose address is loaded, a value carried from the previous iteration, the
// counter used two stages after it moved on and again after the loop, a `?:`, and trip counts from 0 up.
#include <stdint.h>
extern "C" int32_t pipe(const int32_t idx[64], const int32_t t[64], int32_t out[64], int32_t n) {
    int32_t prev = 0, odd = 0;
    int32_t i;
    for (i = 0; i < n; i++) {
        int32_t v = t[idx[i] & 63];
        out[i] = v - prev + i;
        odd += (v & 1) ? i : 1;
        prev = v;
    }
    return i * 100000 + odd * 7 + prev;
}
