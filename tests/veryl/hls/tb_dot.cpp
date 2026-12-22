#include "tb.h"
#include "Vhls_dot.h"
#include "dot.cpp"

int main() {
    Vhls_dot dut;
    reset(dut);
    std::srand(1);
    long cycles = 0;
    for (int trial = 0; trial < 200; trial++) {
        int16_t a[64], b[64];
        for (int i = 0; i < 64; i++) a[i] = std::rand(), b[i] = std::rand();
        int16_t next_a = 0, next_b = 0;
        cycles = run(dut, [&] {
            PORT(dut, a, a);
            PORT(dut, b, b);
            return [&] { dut.i_a_rdata = next_a; dut.i_b_rdata = next_b; };
        });
        int32_t want = dot(a, b);
        if (dut.o_error || (int32_t)dut.o_result != want) {
            std::printf("FAIL: dot trial %d: got %d, want %d\n", trial, (int32_t)dut.o_result, want);
            return 1;
        }
    }
    std::printf("ok: dot, 200 trials, %ld cycles each\n", cycles);
}
