// What the two testbenches share: a clock, and synchronous RAMs on the module's memory ports.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <verilated.h>

#define PORT(dut, n, mem) \
    do { \
        uint32_t addr = (dut).o_##n##_addr; \
        next_##n = (mem)[addr]; \
        if ((dut).o_##n##_we) (mem)[addr] = (dut).o_##n##_wdata; \
    } while (0)

template <class Dut> void reset(Dut &dut) {
    dut.i_start = 0;
    dut.i_clk = 0;
    dut.i_rst = 1;
    dut.eval();
    dut.i_rst = 0; // Veryl's default reset is asynchronous and active low
    dut.eval();
    dut.i_rst = 1;
    dut.eval();
}

// Runs one call and returns the cycles it took. `ports` sees the outputs before the edge and returns the function that
// drives the read data after it.
template <class Dut, class Ports> long run(Dut &dut, Ports ports) {
    for (long cycle = 0; cycle < 100000; cycle++) {
        dut.i_start = cycle == 0;
        dut.i_clk = 0;
        dut.eval();
        auto update = ports();
        dut.i_clk = 1;
        dut.eval();
        update();
        if (cycle > 0 && (dut.o_done || dut.o_error)) return cycle;
    }
    std::puts("FAIL: no o_done");
    std::exit(1);
}
