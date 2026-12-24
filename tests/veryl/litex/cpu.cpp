// The SoC of `soc.py cpu` in Verilator: prints what its serial port sends, up to the firmware's END.
#include "Vsoc.h"
#include <cstdio>
#include <string>

int main() {
    Vsoc soc;
    soc.serial_rx = 1, soc.rst = 1;
    std::string text;
    int phase = -1, bits = 0, value = 0; // 16 clocks a bit
    for (long cycle = 0; cycle < 200'000'000; cycle++) {
        if (cycle == 20) soc.rst = 0;
        soc.clk = 0, soc.eval();
        soc.clk = 1, soc.eval();
        if (phase < 0) {
            if (!soc.serial_tx) phase = 0;
        } else if (++phase == 24 + 16 * bits) { // the middle of data bit `bits`
            if (bits < 8) {
                value |= soc.serial_tx << bits++;
                continue;
            }
            if (value != '\r') text += (char)value, std::putchar(value);
            phase = -1, bits = value = 0;
            if (text.ends_with("\nEND")) return std::puts(""), 0;
        }
    }
    std::puts("\nFAIL: no end of the firmware in 200 million cycles");
    return 1;
}
