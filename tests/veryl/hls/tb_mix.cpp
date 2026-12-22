#include "tb.h"
#include "Vhls_mix.h"
#include "mix.cpp"

int main() {
    Vhls_mix dut;
    reset(dut);
    std::srand(3);
    long cycles = 0;
    for (int trial = 0; trial < 200; trial++) {
        int32_t hw[64], sw[64], idx[64];
        for (int i = 0; i < 64; i++) hw[i] = sw[i] = std::rand() % 2001 - 1000, idx[i] = std::rand();
        int32_t next_x = 0, next_idx = 0;
        cycles = run(dut, [&] {
            PORT(dut, x, hw);
            next_idx = idx[dut.o_idx_addr];
            return [&] { dut.i_x_rdata = next_x; dut.i_idx_rdata = next_idx; };
        });
        int32_t want = mix(sw, idx);
        bool same = !dut.o_error && (int32_t)dut.o_result == want;
        for (int i = 0; i < 64; i++) same = same && hw[i] == sw[i];
        if (!same) {
            std::printf("FAIL: mix trial %d: got %d, want %d\n", trial, (int32_t)dut.o_result, want);
            return 1;
        }
    }
    std::printf("ok: mix, 200 trials, %ld cycles each\n", cycles);
}
