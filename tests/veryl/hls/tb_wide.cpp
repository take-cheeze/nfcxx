// The kernels of wide.cpp, one with each -DKERNEL, on memories with lanes.
#include "tb.h"
#include "wide.cpp"
#include <cstring>
#if KERNEL == 0
#include "Vhls_matvec.h"
using Dut = Vhls_matvec;
#elif KERNEL == 1
#include "Vhls_axpy.h"
using Dut = Vhls_axpy;
#else
#include "Vhls_pairs.h"
using Dut = Vhls_pairs;
#endif

// The row of memory `mem` that port n reads next, after the elements it writes now. Row is the width of the port.
#define ROW(n, mem, Row) \
    static Row next_##n; \
    std::memcpy(&next_##n, (char *)(mem) + dut.o_##n##_addr * sizeof(Row), sizeof(Row)); \
    for (size_t l = 0; l < sizeof(Row) / sizeof *(mem); l++) \
        if (dut.o_##n##_we >> l & 1) \
            std::memcpy((mem) + dut.o_##n##_addr * (sizeof(Row) / sizeof *(mem)) + l, (char *)&dut.o_##n##_wdata + l * sizeof *(mem), sizeof *(mem));

int main() {
    Dut dut;
    reset(dut);
    std::srand(7);
    long cycles = 0;
    int errors = 0;
    for (int trial = 0; trial < 200; trial++) {
        int16_t a[64], x[64];
        for (int i = 0; i < 64; i++) a[i] = std::rand(), x[i] = std::rand();
        bool same = true;
#if KERNEL == 0
        int32_t hw[8] = {}, sw[8] = {};
        cycles = run(dut, [&] {
            ROW(a, a, uint64_t) ROW(x, x, uint64_t) ROW(y, hw, uint64_t)
            return [&] { dut.i_a_rdata = next_a; dut.i_x_rdata = next_x; dut.i_y_rdata = next_y; };
        });
        matvec(a, x, sw);
#elif KERNEL == 1
        int16_t hw[64] = {}, sw[64] = {};
        dut.i_s = trial * 77 - 5000;
        cycles = run(dut, [&] {
            ROW(a, a, uint64_t) ROW(x, x, uint64_t) ROW(y, hw, uint64_t)
            return [&] { dut.i_a_rdata = next_a; dut.i_x_rdata = next_x; dut.i_y_rdata = next_y; };
        });
        axpy(a, x, sw, trial * 77 - 5000);
#else
        int16_t hw[64] = {}, sw[64] = {};
        int off = trial % 6;
        dut.i_off = off;
        cycles = run(dut, [&] {
            ROW(a, a, uint64_t) ROW(y, hw, uint64_t)
            return [&] { dut.i_a_rdata = next_a; dut.i_y_rdata = next_y; };
        });
        if (dut.o_error) {
            errors++;
            if (off == 2) continue;
        }
        same = pairs(a, sw, off) == (int32_t)dut.o_result;
#endif
        if (!same || dut.o_error || std::memcmp(hw, sw, sizeof hw)) {
            std::printf("FAIL: wide kernel %d trial %d\n", KERNEL, trial);
            return 1;
        }
    }
    std::printf("ok: wide kernel %d, 200 trials, %ld cycles in the last, %d stopped\n", KERNEL, cycles, errors);
}
