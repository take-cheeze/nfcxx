#include "tb.h"
#include "Vhls_clip.h"
#include "clip.cpp"

int main() {
    Vhls_clip dut;
    reset(dut);
    std::srand(2);
    long cycles = 0;
    for (int trial = 0; trial < 200; trial++) {
        int32_t hw[64], sw[64];
        for (int i = 0; i < 64; i++) hw[i] = sw[i] = std::rand() % 2001 - 1000;
        int32_t limit = std::rand() % 1000;
        int32_t next_x = 0;
        dut.i_limit = limit;
        cycles = run(dut, [&] {
            PORT(dut, x, hw);
            return [&] { dut.i_x_rdata = next_x; };
        });
        int32_t want = clip(sw, limit);
        bool same = !dut.o_error && (int32_t)dut.o_result == want;
        for (int i = 0; i < 64; i++) same = same && hw[i] == sw[i];
        if (!same) {
            std::printf("FAIL: clip trial %d: got %d, want %d\n", trial, (int32_t)dut.o_result, want);
            return 1;
        }
    }
    std::printf("ok: clip, 200 trials, %ld cycles in the last\n", cycles);
}
