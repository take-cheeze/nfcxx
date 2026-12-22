#include "tb.h"
#include "Vhls_pipe.h"
#include <unistd.h>
#define pipe kernel_pipe // unistd.h has a pipe()
#include "pipe.cpp"

int main() {
    Vhls_pipe dut;
    reset(dut);
    std::srand(6);
    long cycles = 0;
    for (int trial = 0; trial < 200; trial++) {
        int32_t idx[64], t[64], hw[64], sw[64];
        for (int i = 0; i < 64; i++) idx[i] = std::rand(), t[i] = std::rand() % 2001 - 1000, hw[i] = sw[i] = -1;
        int32_t n = trial < 5 ? trial : trial == 5 ? 64 : std::rand() % 65;
        int32_t next_idx = 0, next_t = 0;
        dut.i_n = n;
        cycles = run(dut, [&] {
            next_idx = idx[dut.o_idx_addr];
            next_t = t[dut.o_t_addr];
            if (dut.o_out_we) hw[dut.o_out_addr] = dut.o_out_wdata;
            return [&] { dut.i_idx_rdata = next_idx; dut.i_t_rdata = next_t; dut.i_out_rdata = 0; };
        });
        int32_t want = pipe(idx, t, sw, n);
        bool same = !dut.o_error && (int32_t)dut.o_result == want;
        for (int i = 0; i < 64; i++) same = same && hw[i] == sw[i];
        if (!same) {
            std::printf("FAIL: pipe trial %d (n=%d): got %d, want %d\n", trial, n, (int32_t)dut.o_result, want);
            return 1;
        }
    }
    std::printf("ok: pipe, 200 trials, %ld cycles in the last\n", cycles);
}
