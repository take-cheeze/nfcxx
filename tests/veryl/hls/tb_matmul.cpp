#include "tb.h"
#include "Vhls_matmul.h"
#include "matmul.cpp"

int main() {
    Vhls_matmul dut;
    reset(dut);
    std::srand(5);
    long cycles = 0;
    for (int trial = 0; trial < 200; trial++) {
        int16_t a[64], b[64];
        int32_t hw[64], sw[64];
        for (int i = 0; i < 64; i++) a[i] = std::rand(), b[i] = std::rand(), hw[i] = sw[i] = -1;
        int16_t next_a = 0, next_b = 0;
        int32_t next_c = 0;
        cycles = run(dut, [&] {
            PORT(dut, a, a);
            PORT(dut, b, b);
            PORT(dut, c, hw);
            return [&] { dut.i_a_rdata = next_a; dut.i_b_rdata = next_b; dut.i_c_rdata = next_c; };
        });
        matmul(a, b, sw);
        bool same = !dut.o_error;
        for (int i = 0; i < 64; i++) same = same && hw[i] == sw[i];
        if (!same) {
            std::printf("FAIL: matmul trial %d\n", trial);
            return 1;
        }
    }
    std::printf("ok: matmul, 200 trials, %ld cycles each\n", cycles);
}
