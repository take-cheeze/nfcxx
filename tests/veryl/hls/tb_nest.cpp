// The kernels of nest.cpp, one with each -DKERNEL.
#include "tb.h"
#include "nest.cpp"
#if KERNEL == 0
#include "Vhls_prefix.h"
using Dut = Vhls_prefix;
#elif KERNEL == 1
#include "Vhls_rowsum.h"
using Dut = Vhls_rowsum;
#elif KERNEL == 2
#include "Vhls_rank.h"
using Dut = Vhls_rank;
#else
#include "Vhls_brief.h"
using Dut = Vhls_brief;
#endif

int main() {
    Dut dut;
    reset(dut);
    std::srand(11);
    long cycles = 0;
    for (int trial = 0; trial < 200; trial++) {
        int32_t wide[64], t[64], hw[64], sw[64];
        int16_t narrow[64];
        for (int i = 0; i < 64; i++) {
            wide[i] = std::rand(), narrow[i] = std::rand(), hw[i] = sw[i] = -1;
            t[i] = i == 0 ? INT32_MIN : (i - 32) * 4000 + std::rand() % 4000; // rising, as thresholds are
        }
        int32_t next_a = 0, next_t = 0, next_y = 0;
#if KERNEL == 0
        cycles = run(dut, [&] {
            PORT(dut, a, wide);
            PORT(dut, y, hw);
            return [&] { dut.i_a_rdata = next_a; dut.i_y_rdata = next_y; };
        });
        prefix(wide, sw);
#elif KERNEL == 1
        for (int i = 0; i < 64; i++) hw[i] = sw[i] = wide[i];
        cycles = run(dut, [&] {
            PORT(dut, a, hw);
            return [&] { dut.i_a_rdata = next_a; };
        });
        rowsum(sw);
#else
        cycles = run(dut, [&] {
            PORT(dut, a, narrow);
            PORT(dut, t, t);
            PORT(dut, y, hw);
            return [&] { dut.i_a_rdata = next_a; dut.i_t_rdata = next_t; dut.i_y_rdata = next_y; };
        });
#if KERNEL == 2
        rank(narrow, t, sw);
#else
        brief(narrow, t, sw);
#endif
#endif
        bool same = !dut.o_error;
        for (int i = 0; i < 64; i++) same = same && hw[i] == sw[i];
        if (!same) {
            std::printf("FAIL: nest kernel %d trial %d\n", KERNEL, trial);
            return 1;
        }
    }
    std::printf("ok: nest kernel %d, 200 trials, %ld cycles each\n", KERNEL, cycles);
}
