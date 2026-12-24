// Convolutions of tests/veryl/nvdla/layers.h on the SoC of soc.py, from the SDRAM and back. run.sh defines ANSWERS, the file
// the host computed, FIRST and LAYERS, the first layer and the one after the last, and the sizes of the module's memories.
#include <stdint.h>
#include <stdio.h>
extern "C" {
#include <generated/csr.h>
#include <generated/mem.h>
#include <irq.h>
#include <libbase/uart.h>
#include <system.h>
}
#include "../nvdla/layers.h"

asm(".section .rodata\n.balign 4\nanswers: .incbin \"" ANSWERS "\"\n.balign 4\n.text\n");
extern "C" const int8_t answers[];

// Behind the program.
static int8_t *const feature = (int8_t *)(MAIN_RAM_BASE + 0x400000), *const weight = (int8_t *)(MAIN_RAM_BASE + 0x500000);
static int16_t *const operand = (int16_t *)(MAIN_RAM_BASE + 0x600000);
static int8_t *const out = (int8_t *)(MAIN_RAM_BASE + 0x700000);

static uint32_t now() { // counts down at the system clock
    timer0_update_value_write(1);
    return timer0_value_read();
}

// Whether the k channels are right, and whatever is behind the output was left alone.
static int wrong(const Layer &l, const int8_t *expected) {
    int count = 0;
    const int surface = l.ow() * l.oh() * 8;
    for (int i = 0; i < l.out_bytes(); i++) count += i / surface * 8 + i % 8 < l.k && out[i] != expected[i];
    for (int i = 0; i < 64; i++) count += out[l.out_bytes() + i] != 99;
    return count;
}

extern "C" void hellocpp(void);
void hellocpp(void) {
    timer0_en_write(0);
    timer0_reload_write(~0u);
    timer0_load_write(~0u);
    timer0_en_write(1);
    const int8_t *expected = answers;
    for (int i = 0; i < FIRST; i++) expected += layer(i).out_bytes();
    int bad = 0, split = 0;
    for (int i = FIRST; i < LAYERS; i++) {
        const Layer l = layer(i);
        const Plan p = plan(l);
        fill(l, feature, weight, operand);
        for (int j = 0; j < l.out_bytes() + 64; j++) out[j] = 99;
        flush_cpu_dcache();
        uart_sync(); // its interrupts would be in the time
        const uint32_t t0 = now();
        const Ran ran = run_layer(l, p, feature, weight, operand, out, feature + l.in_bytes());
        const uint32_t cycles = t0 - now();
        flush_cpu_dcache();
        const int errors = wrong(l, expected);
        bad += errors != 0 || !ran.ok, split += ran.runs > 1;
        if (errors || !ran.ok)
            printf("FAIL: layer %d: %d wrong, %s; %dx%dx%d, %d kernels %dx%d, stride %d %d, %d runs\n", i, errors, ran.ok ? "no error" : "stopped",
                   l.w, l.h, l.c, l.k, l.kw, l.kh, l.sx, l.sy, ran.runs);
        else if (i < NAMED)
            printf("layer: %s: %lu cycles, %lu of them computing, in %d runs; %lu products, %lu.%02lu a cycle\n", named[i].name,
                   (unsigned long)cycles, (unsigned long)ran.steps, ran.runs, (unsigned long)l.macs(), (unsigned long)(l.macs() / cycles),
                   (unsigned long)(l.macs() * 100 / cycles % 100));
        if (i == 0) {
            const uint32_t t1 = now();
            plain(l, feature, weight, operand, out);
            const uint32_t cpu = t1 - now();
            bad += wrong(l, expected) != 0;
            printf("layer: the same on the CPU: %lu cycles\n", (unsigned long)cpu);
        }
        expected += l.out_bytes();
    }
    printf("%s: %d layers, %d wrong, %d were split\n", bad ? "FAIL" : "ok", LAYERS - FIRST, bad, split);
    printf("%s\nEND" RUN "\n", bad ? "TEST FAILED" : "TEST PASSED");
    for (;;) {}
}
