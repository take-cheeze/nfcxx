// dot built with --depth=32: the 33rd access is outside the memory.
#include "tb.h"
#include "Vhls_dot.h"

int main() {
    Vhls_dot dut;
    reset(dut);
    int16_t a[32] = {}, b[32] = {};
    int16_t next_a = 0, next_b = 0;
    run(dut, [&] {
        PORT(dut, a, a);
        PORT(dut, b, b);
        return [&] { dut.i_a_rdata = next_a; dut.i_b_rdata = next_b; };
    });
    if (!dut.o_error || dut.o_done) {
        std::puts("FAIL: an index outside the memory did not raise o_error");
        return 1;
    }
    std::puts("ok: out of range index raises o_error");
}
