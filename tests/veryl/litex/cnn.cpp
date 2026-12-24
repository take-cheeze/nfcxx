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

// In .rodata, which is in the SDRAM as the code is.
#define TEXT_(X) #X
#define TEXT(X) TEXT_(X)
#define FILE_AT(NAME, FILE, SIZE)                                                                                     \
    asm(".section .rodata\n.balign 4\n" #NAME ": .incbin \"" DIR "/" FILE "\", 0, " SIZE "\n.balign 4\n.text\n"); \
    extern "C" const int8_t NAME[];
FILE_AT(images, "inputs.bin", TEXT(IMAGES) " * " TEXT(NET_IN))
FILE_AT(expected, "expected.bin", TEXT(IMAGES) " * " TEXT(NET_OUT))
FILE_AT(labels, "labels.bin", TEXT(IMAGES))
FILE_AT(weights, "weights.bin", TEXT(WEIGHT_BYTES))
FILE_AT(operands, "operands.bin", TEXT(OPERAND_BYTES))

static const int DEPTH = sizeof net / sizeof *net;
static const bool KEPT = WEIGHT_BYTES <= WEIGHTS; // all the weights fit into the module at once
// Behind the program: the output of layer i - 1; the first network's input for 0.
static int8_t *cube(int i) {
    if (i == 0) return (int8_t *)images;
    int8_t *at = (int8_t *)(MAIN_RAM_BASE + 0x600000);
    for (int j = 1; j < i; j++) at += net[j - 1].l.out_bytes();
    return at;
}
// How many outputs are not the expected ones. Those are [channel][row][column].
static int apart(const int8_t *expected, int8_t &best) {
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
    static Plan plans[DEPTH];
    static uint64_t cycles[DEPTH], steps[DEPTH];
    const int MOST = 256;
    static Run few[16];
    Run *runs = (Run *)(MAIN_RAM_BASE + 0x5f0000);
    static int first[DEPTH + 1]; // of each layer in runs
    int count = 0;
    long products = 0;
    bool ok = true;
    for (int i = 0; i < DEPTH; i++) plans[i] = plan(net[i].l), ok &= plans[i].kernels != 0, products += net[i].l.macs();
    for (int i = 0; ok && i < DEPTH; i++) {
        prepare(net[i].l, plans[i], cube(net[i].from), KEPT ? weights : weights + net[i].weight, (const int16_t *)(operands + net[i].operand),
                cube(i + 1), [&](const Run &r) { if (count < MOST) runs[count++] = r; else ok = false; },
                KEPT, net[i].weight / (8 * KERNELS), i == 0 ? WEIGHT_BYTES : 0, cube(net[i].with));
        first[i + 1] = count;
    }
    if (count <= 16) { // they fit into the SoC's own RAM, which is quicker
        for (int j = 0; j < count; j++) few[j] = runs[j];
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
            for (int j = first[i]; j < first[i + 1]; j++) execute(runs[j], ran);
            const uint32_t end = now();
            cycles[i] += t - end, steps[i] += ran.steps, stopped += !ran.ok, t = end;
        }
        all += t0 - t;
        for (int i = 0; i < DEPTH; i++) for (int j = first[i]; net[i].from == 0 && j < first[i + 1]; j++)
            runs[j].dma_feature_base += n < IMAGES - 1 ? NET_IN : -(NET_IN) * (IMAGES - 1); // the next image
        if (KEPT) runs[0].dma_weight_load = 0;
        flush_cpu_dcache();
        int8_t best = 0;
        const int bad = apart(&expected[n * NET_OUT], best);
        if (bad && wrong < 20) printf("cnn: image %d: %d outputs are not the expected\n", n, bad);
        wrong += bad != 0, right += best == labels[n];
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
        int8_t best;
        const int bad = apart(expected, best);
        ok &= bad == 0;
        printf("cnn: the CPU alone %lu cycles, %d outputs not the expected\n", (unsigned long)cpu, bad);
    }
    printf("%s\nEND" RUN "\n", ok ? "TEST PASSED" : "TEST FAILED");
    for (;;) {}
}
