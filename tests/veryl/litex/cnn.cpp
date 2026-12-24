// The digit network of tests/veryl/nvdla/cnn_model.py on the SoC of soc.py, a layer after the other on conv.cpp's module. run.sh
// defines DIR, with the network's files, NET, its cnn.h, IMAGES and the sizes of the module's memories.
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
FILE_AT(images, "inputs.bin", TEXT(IMAGES) " * 784")
FILE_AT(expected, "expected.bin", TEXT(IMAGES) " * 10")
FILE_AT(labels, "labels.bin", TEXT(IMAGES))
FILE_AT(weights, "weights.bin", TEXT(WEIGHT_BYTES))
FILE_AT(operands, "operands.bin", TEXT(OPERAND_BYTES))

static const int DEPTH = sizeof net / sizeof *net;
static const bool KEPT = WEIGHT_BYTES <= WEIGHTS; // all the weights fit into the module at once
// Behind the program: the input of layer i, and the output of the last.
static int8_t *cube(int i) { return (int8_t *)(MAIN_RAM_BASE + 0x700000 + i * 0x4000); }

static uint32_t now() { // counts down at the system clock
    timer0_update_value_write(1);
    return timer0_value_read();
}
// A pixel is an atom, whose other 7 channels have weights of 0. A word at a time.
static void spread(const int8_t *image) {
    uint32_t *to = (uint32_t *)cube(0);
    const uint32_t *from = (const uint32_t *)image;
    for (int i = 0; i < 784 / 4; i++, to += 8) {
        const uint32_t four = from[i];
        to[0] = four, to[2] = four >> 8, to[4] = four >> 16, to[6] = four >> 24;
    }
}

extern "C" void hellocpp(void);
void hellocpp(void) {
    timer0_en_write(0);
    timer0_reload_write(~0u);
    timer0_load_write(~0u);
    timer0_en_write(1);
    static Plan plans[DEPTH];
    static uint32_t cycles[DEPTH], steps[DEPTH];
    long products = 0;
    bool ok = true;
    for (int i = 0; i < DEPTH; i++) plans[i] = plan(net[i].l), ok &= plans[i].kernels != 0, products += net[i].l.macs();
    int wrong = 0, stopped = 0, right = 0, runs = 0;
    uint32_t spreading = 0, all = 0;
    uart_sync(); // its interrupts would be in the time
    for (int n = 0; ok && n < IMAGES; n++) {
        const uint32_t t0 = now();
        spread(&images[n * 784]);
        uint32_t t = now();
        spreading += t0 - t;
        for (int i = 0; i < DEPTH; i++) {
            const Ran ran = run_layer(net[i].l, plans[i], cube(i), KEPT ? weights : weights + net[i].weight,
                                      (const int16_t *)(operands + net[i].operand), cube(i + 1), KEPT, net[i].weight / (8 * KERNELS),
                                      n == 0 && i == 0 ? WEIGHT_BYTES : 0);
            const uint32_t end = now();
            cycles[i] += t - end, steps[i] += ran.steps, stopped += !ran.ok, t = end;
            if (n == 0) runs += ran.runs;
        }
        all += t0 - t;
        flush_cpu_dcache();
        const int8_t *y = cube(DEPTH);
        int best = 0, apart = 0;
        for (int k = 0; k < 10; k++) {
            const int at = k / 8 * 8 + k % 8; // one atom for each 8 kernels
            apart += y[at] != expected[n * 10 + k];
            if (y[at] > y[best]) best = at;
        }
        wrong += apart != 0, right += best == labels[n];
    }
    // The first image on the CPU.
    spread(images);
    const uint32_t t1 = now();
    for (int i = 0; i < DEPTH; i++) plain(net[i].l, cube(i), weights + net[i].weight, (const int16_t *)(operands + net[i].operand), cube(i + 1));
    const uint32_t cpu = t1 - now();
    for (int k = 0; k < 10; k++) wrong += cube(DEPTH)[k] != expected[k];
    ok &= wrong == 0 && stopped == 0;
    printf("%s: %d images, %d answers not the expected, %d runs with an error, %d digits right\n", ok ? "ok" : "FAIL", IMAGES, wrong, stopped, right);
    for (int i = 0; i < DEPTH; i++)
        printf("cnn: layer %d: %lu cycles, %lu of them computing; %ld products\n", i, (unsigned long)(cycles[i] / IMAGES),
               (unsigned long)(steps[i] / IMAGES), net[i].l.macs());
    printf("cnn: %lu cycles an image, %lu of them the CPU's to spread it; %d runs, %ld products; the CPU alone %lu\n",
           (unsigned long)(all / IMAGES), (unsigned long)(spreading / IMAGES), runs, products, (unsigned long)cpu);
    printf("%s\nEND\n", ok ? "TEST PASSED" : "TEST FAILED");
    for (;;) {}
}
