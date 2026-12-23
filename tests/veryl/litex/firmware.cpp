// check.h on the SoC's own CPU: the kernels against the same C++ compiled for RISC-V, and the time both take.
#include <stdio.h>
extern "C" {
#include <generated/csr.h>
#include <generated/mem.h>
#include <generated/soc.h>
#include <irq.h>
#include <system.h>
}

template <class T> static void copy(volatile T *to, const volatile T *from, int count) {
    for (int i = 0; i < count; i++) to[i] = from[i];
}
template <class T> static void copy(uint32_t to, const void *from) { *(volatile T *)to = *(const T *)from; }
static void store(uint32_t to, const void *from, int size) {
    if (size == 1) copy<uint8_t>(to, from);
    else if (size == 2) copy<uint16_t>(to, from);
    else copy((volatile uint32_t *)to, (const uint32_t *)from, size / 4);
}
static void load(void *to, uint32_t from, int size) { copy((volatile uint32_t *)to, (const volatile uint32_t *)from, size / 4); }

struct Kernel { void (*start)(uint32_t); uint32_t (*status)(), (*cycles)(); };
#define MATMUL Kernel { matmul_start_write, matmul_status_read, matmul_cycles_read }
#define PIPE Kernel { pipe_start_write, pipe_status_read, pipe_cycles_read }
#define DOT Kernel { dot_start_write, dot_status_read, dot_cycles_read }
#define PIPE_N pipe_arg_n_write
#define PIPE_RESULT pipe_result_read
static void set(void (*csr)(uint32_t), uint32_t value) { csr(value); }
static uint32_t result(uint32_t (*csr)()) { return csr(); }
static uint32_t cycles;
static int run(Kernel k) {
    k.start(1);
    int status;
    while ((status = k.status()) == 0) {}
    cycles = k.cycles();
    return status;
}
#define DMA(K, P, F) K##_dma_##P##_##F##_write
static uint32_t place(int, const void *data, int) { return (uint32_t)data; } // it is in the SoC's memory already
static void fetch(void *, uint32_t, int) { flush_cpu_dcache(); }             // which the kernel changed behind the cache
static volatile int events;
static void done() {
    matmul_ev_pending_write(1);
    events = events + 1;
}
static bool event() {
    bool raised = events == 1;
    events = 0;
    return raised;
}
static void report(const char *what, int n) { printf("%s %d\n", what, n); }
#include "check.h"

static uint32_t now() { // counts down at the system clock
    timer0_update_value_write(1);
    return timer0_value_read();
}

extern "C" void hellocpp(void);
void hellocpp(void) {
    timer0_en_write(0);
    timer0_reload_write(~0u);
    timer0_load_write(~0u);
    timer0_en_write(1);
    irq_attach(MATMUL_INTERRUPT, done);
    matmul_ev_enable_write(1);
    irq_setmask(irq_getmask() | 1 << MATMUL_INTERRUPT);
    bool ok = check_all(200);
    uint32_t t0 = now();
    matmul(a, b, sw);
    uint32_t t1 = now();
    matmul(a, b, sw);
    uint32_t t2 = now();
    store(MATMUL_A_BASE, a, sizeof a), store(MATMUL_B_BASE, b, sizeof b);
    ok = ok && run(MATMUL) == 1;
    load(hw, MATMUL_C_BASE, sizeof hw);
    uint32_t t3 = now();
    ok = ok && same(hw, sw);
    // The same with the kernel's copies, waiting for its interrupt.
    clear(hw);
    event(); // of that run
    uint32_t t4 = now();
    matmul_dma_a_base_write((uint32_t)a), matmul_dma_a_load_write(sizeof a);
    matmul_dma_b_base_write((uint32_t)b), matmul_dma_b_load_write(sizeof b);
    matmul_dma_c_base_write((uint32_t)hw), matmul_dma_c_store_write(sizeof hw);
    uint32_t t5 = now();
    matmul_start_write(1);
    while (events == 0) {}
    uint32_t t6 = now();
    flush_cpu_dcache();
    uint32_t t7 = now();
    ok = ok && event() && matmul_status_read() == 1 && same(hw, sw);
    printf("matmul 8x8 with the kernel's copies: %lu cycles from start to after the interrupt, %lu to set 6 registers before, "
           "%lu to flush the cache after\n", (unsigned long)(t5 - t6), (unsigned long)(t4 - t5), (unsigned long)(t6 - t7));
    printf("matmul 8x8: CPU %lu cycles (%lu the first time), kernel %lu, with the copies %lu\n", (unsigned long)(t1 - t2),
           (unsigned long)(t0 - t1), (unsigned long)cycles, (unsigned long)(t2 - t3));
    printf("%s\nEND\n", ok ? "TEST PASSED" : "TEST FAILED");
    for (;;) {}
}
