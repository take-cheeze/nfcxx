// For runs that overlap: only reads `in`, only writes `out`, at any place in them. o_error behind their ends.
#include <stdint.h>
extern "C" void chain(const int16_t in[64], int32_t out[64], int32_t n, int32_t from, int32_t to, int32_t scale) {
    for (int i = 0; i < n; i++)
        out[to + i] = in[from + i] * scale;
}
