// check.h over the Wishbone pins of the SoC without a CPU, in Verilator.
#include "Vsoc.h"
#include "map.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

static Vsoc dut;
static uint64_t ticks;
static void tick() {
    ticks++;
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

// Runs of chain.cpp in a row, against the same one after the other on a copy of the memory. Which half of the kernel's memories a run
// takes is what its dma_wait allows; the CPU is late at random, so that some begin while others go on and some when all is quiet.
struct Job { int n, from, to, scale, wait, load, store; bool bad; }; // load and store: words of the memory, NONE or NOWHERE. bad: it reads behind `in`
enum { NONE = -1, NOWHERE = -2, WORDS = 1024 };
static uint32_t chain_address(int word) { return word == NOWHERE ? REFUSES_BASE : MAIN_RAM_BASE + word * 4; }
static long chain_queue(const Job &j) {
    long waited = 0;
    while (!result(csr_chain_ready))
        if (waited++ > 100000) std::puts("FAIL: chain is never ready"), std::exit(1);
    set(csr_chain_arg_n, j.n), set(csr_chain_arg_from, j.bad ? 64 : j.from), set(csr_chain_arg_to, j.to), set(csr_chain_arg_scale, j.scale);
    set(csr_chain_dma_in_base, chain_address(j.load)), set(csr_chain_dma_in_load, j.load == NONE ? 0 : j.n * 2);
    set(csr_chain_dma_out_base, chain_address(j.store)), set(csr_chain_dma_out_store, j.store == NONE ? 0 : j.n * 4);
    set(csr_chain_dma_in_at, j.from / 2), set(csr_chain_dma_out_at, j.to), set(csr_chain_dma_wait, j.wait);
    set(csr_chain_start, 1);
    return waited;
}
static int chain_end() {
    int status, limit = 0;
    while ((status = result(csr_chain_status)) == 0)
        if (limit++ > 100000) std::puts("FAIL: chain does not end"), std::exit(1);
    return status;
}
static bool check_chain(int trials) {
    static uint32_t memory[WORDS], got[WORDS];
    static int16_t in[64];
    int late = 0, waits = 0, wrong[4] = {};
    for (uint32_t &v : memory) v = random32();
    store(MAIN_RAM_BASE, memory, sizeof memory);
    set(csr_chain_ev_enable, 1);
    // so that all of `in` is known
    for (int half = 0; half < 2; half++) {
        chain_queue({32, half * 32, half * 32, 0, 2, half * 16, NONE, false});
        for (int i = 0; i < 32; i++) in[half * 32 + i] = memory[half * 16 + i / 2] >> i % 2 * 16;
    }
    if (chain_end() != 1) return false;
    for (int trial = 0; trial < trials; trial++) {
        const int jobs = 1 + random32() % 8;
        int from = random32() % 2, to = random32() % 2;
        bool bad = false, nowhere = false;
        set(csr_chain_ev_pending, 1);
        for (int k = 0; k < jobs; k++) {
            Job j;
            j.n = 2 + random32() % 16 * 2, j.wait = k == 0 ? 2 : random32() % 3;
            const bool loads = random32() % 4;
            from = loads && j.wait == 0 ? 1 - from : random32() % 2;
            to = j.wait < 2 ? 1 - to : random32() % 2;
            j.from = from * 32, j.to = to * 32;
            j.scale = random32(), j.bad = random32() % 16 == 0;
            // What was stored before can be loaded only by a run that waits for it.
            j.load = !loads ? NONE : random32() % 32 == 0 ? NOWHERE : random32() % (j.wait == 2 ? WORDS - 16 : WORDS / 2 - 16);
            j.store = random32() % 8 == 0 ? NONE : random32() % 32 == 0 ? NOWHERE : WORDS / 2 + random32() % (WORDS / 2 - 32);
            if (j.load >= 0)
                for (int i = 0; i < j.n; i++) in[j.from + i] = memory[j.load + i / 2] >> i % 2 * 16;
            int32_t out[32];
            for (int i = 0; i < j.n; i++) out[i] = (int32_t)((uint32_t)in[j.from + i] * (uint32_t)j.scale);
            if (!j.bad && j.store >= 0) memcpy(memory + j.store, out, j.n * 4);
            bad |= j.bad, nowhere |= j.load == NOWHERE || (!j.bad && j.store == NOWHERE);
            if (chain_queue(j)) waits++;
            if (random32() % 4 == 0) {
                late++;
                for (int i = random32() % 400; i > 0; i--) tick();
            }
        }
        const int status = chain_end();
        wrong[status]++;
        if (bad && nowhere ? status < 2 : status != (bad ? 2 : nowhere ? 3 : 1))
            return std::printf("FAIL: chain: trial %d ends with status %d\n", trial, status), false;
        if (result(csr_chain_status) != (uint32_t)status || !(dut.irq >> irq_chain & 1)) return std::puts("FAIL: chain: its status or interrupt"), false;
        load(got, MAIN_RAM_BASE, sizeof got);
        for (int i = 0; i < WORDS; i++)
            if (got[i] != memory[i]) return std::printf("FAIL: chain: trial %d, word %d is %x, not %x\n", trial, i, got[i], memory[i]), false;
    }
    if (trials >= 100 && (!late || !waits || !wrong[1] || !wrong[2] || !wrong[3])) return std::puts("FAIL: chain: a case that did not come up"), false;
    long time[2];
    for (int serial = 0; serial < 2; serial++) {
        const uint64_t before = ticks;
        for (int k = 0; k < 16; k++) chain_queue({32, k % 2 * 32, k % 2 * 32, 3, serial * 2, k * 16, WORDS / 2 + k * 32, false});
        if (chain_end() != 1) return std::puts("FAIL: chain: the runs in a row"), false;
        time[serial] = ticks - before;
    }
    std::printf("ok: chain, runs that overlap, trials %d; 16 runs: %ld cycles, %ld one after the other\n", trials, time[0], time[1]);
    return time[0] < time[1];
}

int main(int argc, char **argv) {
    dut.rst = 1;
    for (int i = 0; i < 5; i++) tick();
    dut.rst = 0;
    set(csr_matmul_ev_enable, 1);
    if (!check_all(argc > 1 ? std::atoi(argv[1]) : 100) || !check_chain(argc > 1 ? std::atoi(argv[1]) : 100)) return 1;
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
