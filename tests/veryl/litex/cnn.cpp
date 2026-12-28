// A network that scripts/onnx-nvdla.rb converted on the SoC of soc.py, a layer after the other on conv.cpp's module. run.sh defines DIR,
// with the network's files, NET, its net.h, IMAGES, how many PASSES to make over them, the sizes of the module's memories and
// CPU_PRODUCTS, up to how many products of a network it runs on the CPU alone as well.
#include <stdint.h>
#include <stdio.h>
extern "C" {
#include <generated/csr.h>
#include <generated/mem.h>
#include <irq.h>
#include <libbase/uart.h>
#include <system.h>
}
#define LAYERS 0
#define IN_RAM __attribute__((section(".data.wait")))
#include "../nvdla/layers.h"
#include NET

extern "C" char _edata_rom[]; // the end of the program in the SDRAM
#define LABEL_BYTES 1
#if NET_OUT > 256
#undef LABEL_BYTES
#define LABEL_BYTES 2
#endif

// In .rodata, which is in the SDRAM as the code is.
#define TEXT_(X) #X
#define TEXT(X) TEXT_(X)
#define FILE_AT(NAME, FILE, SIZE)                                                                                     \
    asm(".section .rodata\n.balign 4\n" #NAME ": .incbin \"" DIR "/" FILE "\", 0, " SIZE "\n.balign 4\n.text\n"); \
    extern "C" const int8_t NAME[];
FILE_AT(images, "inputs.bin", TEXT(IMAGES) " * " TEXT(NET_IN))
FILE_AT(expected, "expected.bin", TEXT(IMAGES) " * " TEXT(NET_OUT))
FILE_AT(labels, "labels.bin", TEXT(IMAGES) " * " TEXT(LABEL_BYTES))
FILE_AT(weights, "weights.bin", TEXT(WEIGHT_BYTES))
FILE_AT(operands, "operands.bin", TEXT(OPERAND_BYTES))
#include RUNS_H
FILE_AT(run_list, "runs.bin", TEXT(WRITES) " * 8") // of runs.cpp

static const int DEPTH = sizeof net / sizeof *net;
// 1: the CPU waits for the end of each layer, for its time. 0: the copier has one list of runs for all, and a layer begins in the one before.
#ifndef TIMES
#define TIMES 0
#endif
static const bool KEPT = WEIGHT_BYTES <= WEIGHTS && !NET_SMALL; // all the weights fit into the module at once
// The output of layer i - 1, at the SDRAM's end; the first image for 0.
static int8_t *cube(int i) {
    if (i == 0) return (int8_t *)images;
    return (int8_t *)(MAIN_RAM_BASE + MAIN_RAM_SIZE - (NET_BYTES + 7) / 8 * 8) + net[i - 1].at;
}
// How many outputs are not the expected ones. Those are [channel][row][column].
static int apart(const int8_t *expected, int &best) {
    const Layer &l = net[DEPTH - 1].l;
    const int size = l.ow() * l.oh();
    const int8_t *y = cube(DEPTH);
    int count = 0, most = -129;
    for (int k = 0; k < l.k; k++)
        for (int j = 0; j < size; j++) {
            const int v = y[(k / 8 * size + j) * 8 + k % 8];
            count += v != *expected++;
            if (v > most) most = v, best = k;
        }
    return count;
}

static void run_on_cpu(int i, int image) {
    const auto at = [&](int j) { return j == 0 ? images + image * NET_IN : cube(j); };
    cpu_run(net[i].cpu, net[i].l.k, net[i].l.ow(), net[i].l.oh(), at(net[i].from), at(net[i].with), cube(i + 1));
}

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
    // The rest of the SDRAM is for what is too large for the SoC's own RAM.
    struct Rest { uint64_t cycles[DEPTH], steps[DEPTH]; };
    Rest *const rest = (Rest *)(((uint32_t)_edata_rom + 7) / 8 * 8);
    const int bytes = MAIN_RAM_BASE + MAIN_RAM_SIZE - (NET_BYTES + 7) / 8 * 8 - (uint32_t)rest;
    if (bytes < (int)sizeof(Rest)) {
        printf("FAIL: the SDRAM is too small, by more than %d bytes: fewer IMAGES\nTEST FAILED\nEND" RUN "\n", (int)sizeof(Rest) - bytes);
        for (;;) {}
    }
    uint64_t *const cycles = rest->cycles, *const steps = rest->steps;
    for (int i = 0; i < DEPTH; i++) cycles[i] = steps[i] = 0;
    long products = 0;
    bool ok = true;
    for (int i = 0; i < DEPTH; i++) products += net[i].cpu.op ? 0 : net[i].l.macs();
    int kept_at = 0; // the run that loads the weights that stay in the module: the first of the module's first layer
    while (net[kept_at].cpu.op) kept_at++;
    // The real addresses, of the registers and of what is in the SDRAM.
#define ADDRESS(_, R) (uint32_t)CSR_CONV_##R##_ADDR,
    static const uint32_t registers[] = {(uint32_t)CSR_CONV_START_ADDR, CONV_REGISTERS(ADDRESS)};
    const uint32_t places[] = {0, (uint32_t)images, (uint32_t)weights, (uint32_t)operands, (uint32_t)cube(DEPTH) - net[DEPTH - 1].at};
    Write *const runs = (Write *)run_list;
    for (Write *w = runs; w != runs + WRITES; w++) {
        if (w->address == ~0u) continue;
        w->address = registers[w->address];
        if (w->address == CSR_CONV_DMA_FEATURE_BASE_ADDR || w->address == CSR_CONV_DMA_WEIGHT_BASE_ADDR || w->address == CSR_CONV_DMA_OPERAND_BASE_ADDR || w->address == CSR_CONV_DMA_OUT_BASE_ADDR)
            w->value = (w->value & 0xfffffff) + places[w->value >> 28];
    }
    flush_cpu_dcache();
    int wrong = 0, stopped = 0, right = 0;
    uint64_t all = 0;
    uart_sync(); // its interrupts would be in the time
    for (int pass = 0; ok && pass < PASSES; pass++) for (int n = 0; n < IMAGES; n++) {
        const uint32_t t0 = now();
        uint32_t t = t0;
        for (int i = 0; i < DEPTH; i++) {
            if (net[i].cpu.op) {
                flush_cpu_dcache(); // what the copier wrote
                run_on_cpu(i, n);
                flush_cpu_dcache();
                const uint32_t end = now();
                cycles[i] += t - end, t = end;
                continue;
            }
            if (TIMES ? second[i + 1] : i > 0 && !net[i - 1].cpu.op) continue; // its runs are with the next one's, or in the list begun before
            Ran ran;
            conv_list_base_write((uint32_t)&runs[first[i]] / 4);
            conv_list_pairs_write(pairs[i]);
            finish(ran);
            const uint32_t end = now();
            cycles[i] += t - end, steps[i] += ran.steps, stopped += !ran.ok, t = end;
        }
        all += t0 - t;
        for (int i = 0; i < DEPTH; i++) for (int w = first[i]; net[i].from == 0 && w < first[i + 1]; w++)
            if (runs[w].address == CSR_CONV_DMA_FEATURE_BASE_ADDR) runs[w].value += n < IMAGES - 1 ? NET_IN : -(NET_IN) * (IMAGES - 1); // the next image
        for (int w = first[kept_at]; KEPT && w < first[kept_at] + pairs[kept_at]; w++)
            if (runs[w].address == CSR_CONV_DMA_WEIGHT_LOAD_ADDR) runs[w].value = 0;
        flush_cpu_dcache();
        int best = 0;
        const int bad = apart(&expected[n * NET_OUT], best);
        if (bad && wrong < 20) printf("cnn: image %d: %d outputs are not the expected\n", n, bad);
        wrong += bad != 0, right += best == (LABEL_BYTES == 1 ? (uint8_t)labels[n] : ((const uint16_t *)labels)[n]);
    }
    ok &= wrong == 0 && stopped == 0;
    printf("%s: %d images, %d times, %d answers not the expected, %d runs with an error, %d labels right\n", ok ? "ok" : "FAIL", IMAGES, PASSES, wrong, stopped, right);
    for (int i = 0; TIMES && i < DEPTH; i++)
        printf("cnn: layer %d: %lu cycles, %lu of them computing; %ld products\n", i, (unsigned long)(cycles[i] / IMAGES / PASSES),
               (unsigned long)(steps[i] / IMAGES / PASSES), net[i].l.macs());
    printf("cnn: %lu cycles an image; %d runs, %d pairs of layers in turns, %ld products\n", (unsigned long)(all / IMAGES / PASSES), RUNS, PAIRS_MADE, products);
    if (products <= CPU_PRODUCTS && !NET_SMALL) { // the first image on the CPU
        uart_sync();
        const uint32_t t = now();
        for (int i = 0; i < DEPTH; i++)
            if (net[i].cpu.op) run_on_cpu(i, 0);
            else plain(net[i].l, cube(net[i].from), weights + net[i].weight, (const int16_t *)(operands + net[i].operand), cube(i + 1), cube(net[i].with));
        const uint32_t cpu = t - now();
        int best;
        const int bad = apart(expected, best);
        ok &= bad == 0;
        printf("cnn: the CPU alone %lu cycles, %d outputs not the expected\n", (unsigned long)cpu, bad);
    }
    printf("%s\nEND" RUN "\n", ok ? "TEST PASSED" : "TEST FAILED");
    for (;;) {}
}
