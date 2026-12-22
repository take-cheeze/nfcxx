#include "tb.h"
#include "Vhls_fir.h"
#include "fir.cpp"

int main() {
    Vhls_fir dut;
    reset(dut);
    std::srand(4);
    long cycles = 0;
    for (int trial = 0; trial < 200; trial++) {
        int16_t x[64], h[64];
        int32_t hw[64], sw[64];
        for (int i = 0; i < 64; i++) x[i] = std::rand(), h[i] = std::rand(), hw[i] = sw[i] = -1;
        int16_t next_x = 0, next_h = 0;
        int32_t next_y = 0;
        cycles = run(dut, [&] {
            PORT(dut, x, x);
            PORT(dut, h, h);
            PORT(dut, y, hw);
            return [&] { dut.i_x_rdata = next_x; dut.i_h_rdata = next_h; dut.i_y_rdata = next_y; };
        });
        fir(x, h, sw);
        bool same = !dut.o_error;
        for (int i = 0; i < 64; i++) same = same && hw[i] == sw[i];
        if (!same) {
            std::printf("FAIL: fir trial %d\n", trial);
            return 1;
        }
    }
    std::printf("ok: fir, 200 trials, %ld cycles each\n", cycles);
}
