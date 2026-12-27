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

#ifdef STRESS
// All multipliers busy with random numbers while the CPU reads and writes the SDRAM: what takes the most current. A build whose SDRAM clock had
// too little margin passed the BIOS's test and stopped here at once. Returns how many words were wrong.
static int stress(Ran &ran) {
    uint32_t *const words = (uint32_t *)feature;
    const auto value = [](uint32_t i) { i *= 0x2c1b3c6d, i ^= i >> 12; return i * 0x297a2d39; };
    enum { COUNT = 1 << 18 };
    for (int i = 0; i < COUNT; i++) words[i] = value(i);
    flush_cpu_dcache();
    // One output after the other of a kernel of 8 rows of 64, all in the input: 131072 steps for 256 of them.
    Run r = {};
    r.arg_w = 64, r.arg_h = 8, r.arg_line = r.arg_surface = 64, r.arg_atoms = 1, r.arg_kernels = KERNELS == 4 ? 8 : KERNELS, r.arg_kw = 64, r.arg_kh = 8;
    r.arg_wide = KERNELS == 4; // all 64 multipliers
    r.arg_ow = r.arg_oh = 16, r.arg_out_surface = 256, r.arg_clip = 8;
    r.dma_feature_base = r.dma_weight_base = r.dma_operand_base = r.dma_out_base = (uint32_t)words;
    r.dma_feature_load = FEATURES, r.dma_weight_load = WEIGHTS, r.dma_operand_load = OPERANDS * 2, r.dma_wait = 2;
    execute(r, ran), finish(ran);
    r.dma_feature_load = r.dma_weight_load = r.dma_operand_load = 0;
    execute(r, ran);
    int bad = 0;
    for (int pass = 0; pass < 12; pass++) {
        for (int i = 0; i < COUNT; i++) {
            if (i % 1024 == 0 && conv_ready_read()) conv_start_write(1), ran.runs++;
            if (pass & 1) words[i] = value(i + pass);
            else bad += words[i] != value(pass ? i + pass - 1 : i);
        }
        flush_cpu_dcache();
    }
    finish(ran);
    return bad;
}
#endif

extern "C" void hellocpp(void);
void hellocpp(void) {
    timer0_en_write(0);
    timer0_reload_write(~0u);
    timer0_load_write(~0u);
    timer0_en_write(1);
    const int8_t *expected = answers;
    Layer a, b;
    for (int i = 0; i < FIRST; i++) {
        expected += layer(i).out_bytes();
        if (paired(i)) layers(i, a, b), expected += b.out_bytes();
    }
    int bad = 0, split = 0, pairs = 0;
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
#if KERNELS == 4
        if (!paired(i)) continue;
        layers(i, a, b);
        int8_t *const weight_b = weight + a.kernels() * a.kernel_bytes();
        int16_t *const operand_b = operand + a.kernels() * 2;
        fill(a, feature, weight, operand), fill(b, nullptr, weight_b, operand_b);
        for (int j = 0; j < b.out_bytes() + 64; j++) out[j] = 99;
        flush_cpu_dcache();
        const Ran both = run_both(a, b, feature, weight, operand, weight_b, operand_b, out);
        flush_cpu_dcache();
        const int off = wrong(b, expected);
        bad += off != 0 || !both.ok, pairs++;
        if (off || !both.ok)
            printf("FAIL: pair %d: %d wrong, %s; %dx%dx%d, %d kernels %dx%d, then %d %dx%d, stride %d %d, %d runs\n", i, off, both.ok ? "no error" : "stopped",
                   a.w, a.h, a.c, a.k, a.kw, a.kh, b.k, b.kw, b.kh, b.sx, b.sy, both.runs);
        expected += b.out_bytes();
#endif
    }
#ifdef STRESS
    uart_sync();
    Ran ran;
    const int errors = stress(ran);
    printf("%s: %d words wrong in the SDRAM while the module computed %lu cycles\n", errors || !ran.ok ? "FAIL" : "ok", errors, (unsigned long)ran.steps);
    bad += errors || !ran.ok;
#endif
    printf("%s: %d layers, %d wrong, %d were split; %d pairs of layers together\n", bad ? "FAIL" : "ok", LAYERS - FIRST, bad, split, pairs);
    printf("%s\nEND" RUN "\n", bad ? "TEST FAILED" : "TEST PASSED");
    for (;;) {}
}
