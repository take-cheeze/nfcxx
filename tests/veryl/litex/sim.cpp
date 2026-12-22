// check.h over the Wishbone pins of the SoC without a CPU, in Verilator.
#include "Vsoc.h"
#include "map.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

static Vsoc dut;
static void tick() {
    dut.clk = 0, dut.eval();
    dut.clk = 1, dut.eval();
}
static bool bus_error;
static uint32_t access(uint32_t address, bool write, uint32_t value, int sel) {
    dut.wb_adr = address >> 2, dut.wb_dat_w = value, dut.wb_sel = sel, dut.wb_we = write, dut.wb_cyc = dut.wb_stb = 1;
    dut.clk = 0, dut.eval();
    for (int limit = 0; !dut.wb_ack && !dut.wb_err; tick(), dut.clk = 0, dut.eval())
        if (limit++ > 1000) std::puts("FAIL: the bus does not answer"), std::exit(1);
    bus_error = dut.wb_err;
    uint32_t read = dut.wb_dat_r;
    tick();
    dut.wb_cyc = dut.wb_stb = 0;
    tick();
    return read;
}
static void store(uint32_t to, const void *from, int size) {
    if (size < 4) {
        uint32_t v = 0;
        memcpy((char *)&v + to % 4, from, size);
        access(to, true, v, ((1 << size) - 1) << to % 4);
        return;
    }
    for (int i = 0; i < size; i += 4) {
        uint32_t v;
        memcpy(&v, (const char *)from + i, 4);
        access(to + i, true, v, 15);
    }
}
static void load(void *to, uint32_t from, int size) {
    for (int i = 0; i < size; i += 4) {
        uint32_t v = access(from + i, false, 0, 15);
        memcpy((char *)to + i, &v, 4);
    }
}
struct Kernel { uint32_t start, status, cycles, memory; };
#define KERNEL(N, MEMORY) Kernel { CSR_##N##_START_ADDR, CSR_##N##_STATUS_ADDR, CSR_##N##_CYCLES_ADDR, MEMORY }
#define MATMUL KERNEL(MATMUL, MATMUL_A_BASE)
#define PIPE KERNEL(PIPE, PIPE_T_BASE)
#define DOT KERNEL(DOT, DOT_A_BASE)
#define MATVEC KERNEL(MATVEC, MATVEC_A_BASE)
#define PIPE_N CSR_PIPE_ARG_N_ADDR
#define PIPE_RESULT CSR_PIPE_RESULT_ADDR
static void set(uint32_t csr, uint32_t value) { access(csr, true, value, 15); }
static uint32_t result(uint32_t csr) { return access(csr, false, 0, 15); }
static bool collided;
static int run(Kernel k) {
    set(k.start, 1);
    if (result(k.status) == 0 && access(k.memory, true, ~0u, 15), bus_error) collided = true; // the kernel's memory is not the bus's now
    int status, limit = 0;
    while ((status = result(k.status)) == 0)
        if (limit++ > 100000) return 0;
    uint32_t cycles = result(k.cycles);
    if (status != 3 && (cycles == 0 || cycles > 5000)) return 0;
    return status;
}
#define DMA(K, P, F) csr_##K##_dma_##P##_##F
static uint32_t place(int slot, const void *data, int size) {
    store(MAIN_RAM_BASE + slot * 0x100, data, size);
    return MAIN_RAM_BASE + slot * 0x100;
}
static void fetch(void *to, uint32_t address, int size) { load(to, address, size); }
static bool event() { // the interrupt line and the pending bit, which this clears
    bool line = dut.irq >> irq_matmul & 1;
    bool pending = result(csr_matmul_ev_pending) & 1;
    set(csr_matmul_ev_pending, 1);
    dut.eval();
    return line && pending && !(dut.irq >> irq_matmul & 1);
}
static void report(const char *what, int n) { std::printf("%s %d\n", what, n); }
#include "check.h"

int main(int argc, char **argv) {
    dut.rst = 1;
    for (int i = 0; i < 5; i++) tick();
    dut.rst = 0;
    set(csr_matmul_ev_enable, 1);
    if (!check_all(argc > 1 ? std::atoi(argv[1]) : 100)) return 1;
    // what the copies cost on this bus, whose memory answers in a cycle
    set(DMA(matmul, a, load), sizeof a), set(DMA(matmul, b, load), sizeof b), set(DMA(matmul, c, base), MAIN_RAM_BASE + 0x200);
    set(DMA(matmul, c, store), sizeof hw);
    set(MATMUL.start, 1);
    long busy = 0;
    for (tick(); !(dut.irq >> irq_matmul & 1); tick())
        if (busy++ > 5000) return std::puts("FAIL: the last run"), 1;
    if (result(MATMUL.status) != 1) return std::puts("FAIL: the last run"), 1;
    std::printf("matmul: %u cycles, %ld with the copies of 512 bytes\n", result(MATMUL.cycles), busy);
    if (!collided) return std::puts("FAIL: no access to a running kernel's memory was refused"), 1;
    return 0;
}
