// check.h on the SoC's own CPU: the kernels against the same C++ compiled for RISC-V, and the time both take.
#include <stdio.h>
extern "C" {
#include <generated/csr.h>
#include <generated/mem.h>
#include <generated/soc.h>
#include <irq.h>
#include <libbase/uart.h>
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
static uint32_t *const sdram = (uint32_t *)(MAIN_RAM_BASE + 0x100000); // the firmware's own arrays are in the SoC's RAM
static uint32_t place(int slot, const void *data, int size) { // at another address in each trial, over the SDRAM's banks too
    static uint32_t at;
    if (slot == 0) at = (at + 17) % 4096;
    uint32_t to = (uint32_t)(sdram + at + slot * 64);
    store(to, data, size);
    return to;
}
static void fetch(void *to, uint32_t address, int size) {
    flush_cpu_dcache(); // the kernel changed the memory behind it
    load(to, address, size);
}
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

// The port sends what was printed by interrupts, for a thousand cycles a character and more: not while something is timed.
static void quiet() {
    uart_sync();
    irq_setmask(irq_getmask() & ~(1 << UART_INTERRUPT));
}
static void printing() { irq_setmask(irq_getmask() | 1 << UART_INTERRUPT); }

static uint32_t now() { // counts down at the system clock
    timer0_update_value_write(1);
    return timer0_value_read();
}

// matmul with the kernel's copies of arrays at p, q and to: until its status says so, and until its interrupt has been served.
// The second run of each is the one to look at: the first also loads the code into the cache.
static bool time_copies(const char *where, int16_t *p, int16_t *q, int32_t *to) {
    if (p != a) copy(p, a, 64), copy(q, b, 64);
    matmul_dma_a_base_write((uint32_t)p), matmul_dma_a_load_write(sizeof a);
    matmul_dma_b_base_write((uint32_t)q), matmul_dma_b_load_write(sizeof b);
    matmul_dma_c_base_write((uint32_t)to), matmul_dma_c_store_write(sizeof hw);
    uint32_t polled = 0, served = 0;
    quiet();
    bool ok = true;
    for (int i = 0; i < 2; i++) {
        clear(*(int32_t (*)[64])to);
        matmul_ev_enable_write(0);
        uint32_t t0 = now();
        matmul_start_write(1);
        for (uint32_t status = 0; status == 0;) { // the time in the loop: the code after it may not be in the cache
            status = matmul_status_read();
            polled = t0 - now();
        }
        matmul_ev_pending_write(1);
        flush_cpu_dcache();
        ok = ok && same(to, sw);
        clear(*(int32_t (*)[64])to);
        matmul_ev_enable_write(1);
        events = 0;
        uint32_t t1 = now();
        matmul_start_write(1);
        while (events == 0) {}
        served = t1 - now();
        flush_cpu_dcache();
        ok = ok && event() && matmul_status_read() == 1 && same(to, sw);
    }
    printing();
    printf("matmul 8x8, the kernel copying from and to %s: %lu cycles, %lu with its interrupt\n", where, (unsigned long)polled, (unsigned long)served);
    return ok;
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
    quiet();
    uint32_t t0 = now();
    matmul(a, b, sw);
    uint32_t t1 = now();
    matmul(a, b, sw);
    uint32_t t2 = now();
    store(MATMUL_A_BASE, a, sizeof a), store(MATMUL_B_BASE, b, sizeof b);
    ok = ok && run(MATMUL) == 1;
    load(hw, MATMUL_C_BASE, sizeof hw);
    uint32_t t3 = now();
    printing();
    ok = ok && same(hw, sw);
#ifndef COPIES_FROM_SDRAM
    ok = time_copies("the SoC's RAM", a, b, hw) && ok;
#endif
    ok = time_copies("the SDRAM", (int16_t *)sdram, (int16_t *)sdram + 64, (int32_t *)sdram + 64) && ok;
    printf("matmul 8x8: CPU %lu cycles (%lu the first time), kernel %lu, with the copies %lu\n", (unsigned long)(t1 - t2),
           (unsigned long)(t0 - t1), (unsigned long)cycles, (unsigned long)(t2 - t3));
    printf("%s\nEND" RUN "\n", ok ? "TEST PASSED" : "TEST FAILED");
    for (;;) {}
}
