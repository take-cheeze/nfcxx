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

static const int DEPTH = sizeof net / sizeof *net;
static const bool KEPT = WEIGHT_BYTES <= WEIGHTS; // all the weights fit into the module at once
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
    // The rest of the SDRAM is for what is too large for the SoC's own RAM: this and the runs.
    struct Rest { Plan plans[DEPTH]; uint64_t cycles[DEPTH], steps[DEPTH]; int first[DEPTH + 1]; Write runs[]; };
    Rest *const rest = (Rest *)(((uint32_t)_edata_rom + 7) / 8 * 8);
    const int bytes = MAIN_RAM_BASE + MAIN_RAM_SIZE - (NET_BYTES + 7) / 8 * 8 - (uint32_t)rest;
    if (bytes < (int)sizeof(Rest)) {
        printf("FAIL: the SDRAM is too small, by more than %d bytes: fewer IMAGES\nTEST FAILED\nEND" RUN "\n", (int)sizeof(Rest) - bytes);
        for (;;) {}
    }
    const int MOST = (bytes - (int)sizeof(Rest)) / (int)sizeof(Write);
    Plan *const plans = rest->plans;
    uint64_t *const cycles = rest->cycles, *const steps = rest->steps;
    int *const first = rest->first; // of each layer in runs, where each run is a number of writes and then those
    for (int i = 0; i < DEPTH; i++) cycles[i] = steps[i] = 0;
    first[0] = 0;
    const int FEW = 280;
    static Write few[FEW];
    Write *runs = rest->runs;
    int count = 0, writes = 0;
    long products = 0;
    bool ok = true;
    for (int i = 0; i < DEPTH; i++) plans[i] = plan(net[i].l), ok &= plans[i].kernels != 0, products += net[i].l.macs();
    Run before;
    for (int i = 0; ok && i < DEPTH; i++) {
        prepare(net[i].l, plans[i], cube(net[i].from), KEPT ? weights : weights + net[i].weight, (const int16_t *)(operands + net[i].operand),
                cube(i + 1), [&](const Run &r) {
                    if (writes + 1 + (int)(sizeof(Run) / 4) > MOST) { ok = false; return; }
                    const int n = record(count ? &before : nullptr, r, &runs[writes + 1], net[i].from == 0 ? CSR_CONV_DMA_FEATURE_BASE_ADDR : 0);
                    runs[writes].value = n, writes += 1 + n, before = r, count++;
                }, KEPT, net[i].weight / (8 * KERNELS), i == 0 ? WEIGHT_BYTES : 0, cube(net[i].with));
        first[i + 1] = writes;
    }
    if (writes <= FEW) { // they fit into the SoC's own RAM, which is quicker
        for (int j = 0; j < writes; j++) few[j] = runs[j];
        runs = few;
    }
    int wrong = 0, stopped = 0, right = 0;
    uint64_t all = 0;
    uart_sync(); // its interrupts would be in the time
    for (int pass = 0; ok && pass < PASSES; pass++) for (int n = 0; n < IMAGES; n++) {
        const uint32_t t0 = now();
        uint32_t t = t0;
        for (int i = 0; i < DEPTH; i++) {
            Ran ran;
            for (int j = first[i]; j < first[i + 1]; j += 1 + runs[j].value) execute(&runs[j + 1], runs[j].value, ran);
            finish(ran);
            const uint32_t end = now();
            cycles[i] += t - end, steps[i] += ran.steps, stopped += !ran.ok, t = end;
        }
        all += t0 - t;
        for (int i = 0; i < DEPTH; i++) for (int j = first[i]; net[i].from == 0 && j < first[i + 1]; j += 1 + runs[j].value)
            for (int w = j + 1; w <= j + (int)runs[j].value; w++)
                if (runs[w].address == CSR_CONV_DMA_FEATURE_BASE_ADDR) runs[w].value += n < IMAGES - 1 ? NET_IN : -(NET_IN) * (IMAGES - 1); // the next image
        for (int w = 1; KEPT && w <= (int)runs[0].value; w++)
            if (runs[w].address == CSR_CONV_DMA_WEIGHT_LOAD_ADDR) runs[w].value = 0;
        flush_cpu_dcache();
        int best = 0;
        const int bad = apart(&expected[n * NET_OUT], best);
        if (bad && wrong < 20) printf("cnn: image %d: %d outputs are not the expected\n", n, bad);
        wrong += bad != 0, right += best == (LABEL_BYTES == 1 ? (uint8_t)labels[n] : ((const uint16_t *)labels)[n]);
    }
    ok &= wrong == 0 && stopped == 0;
    printf("%s: %d images, %d times, %d answers not the expected, %d runs with an error, %d labels right\n", ok ? "ok" : "FAIL", IMAGES, PASSES, wrong, stopped, right);
    for (int i = 0; i < DEPTH; i++)
        printf("cnn: layer %d: %lu cycles, %lu of them computing; %ld products\n", i, (unsigned long)(cycles[i] / IMAGES / PASSES),
               (unsigned long)(steps[i] / IMAGES / PASSES), net[i].l.macs());
    printf("cnn: %lu cycles an image; %d runs, %ld products\n", (unsigned long)(all / IMAGES / PASSES), count, products);
    if (products <= CPU_PRODUCTS) { // the first image on the CPU
        uart_sync();
        const uint32_t t = now();
        for (int i = 0; i < DEPTH; i++)
            plain(net[i].l, cube(net[i].from), weights + net[i].weight, (const int16_t *)(operands + net[i].operand), cube(i + 1), cube(net[i].with));
        const uint32_t cpu = t - now();
        int best;
        const int bad = apart(expected, best);
        ok &= bad == 0;
        printf("cnn: the CPU alone %lu cycles, %d outputs not the expected\n", (unsigned long)cpu, bad);
    }
    printf("%s\nEND" RUN "\n", ok ? "TEST PASSED" : "TEST FAILED");
    for (;;) {}
}
