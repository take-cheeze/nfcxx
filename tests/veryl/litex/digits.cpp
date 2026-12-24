// The digit classifier of tests/veryl/onnx/mnist_model.py on the SoC of soc.py: its tables and images are in the SDRAM, and the
// kernel fetches them and stores its answers by itself. run.sh defines DIR, MODEL and DIMS (what onnx-veryl.rb and mnist_model.py wrote) and
// IMAGES. The answers have to be onnxruntime's.
#include <stdint.h>
#include <stdio.h>
extern "C" {
#include <generated/csr.h>
#include <generated/mem.h>
#include <irq.h>
#include <libbase/uart.h>
#include <system.h>
}
#include MODEL
#include DIMS

// In .rodata, which is in the SDRAM as the code is.
#define FILE_AT(NAME, FILE, SIZE)                                                                                        \
    asm(".section .rodata\n.balign 4\n" #NAME ": .incbin \"" DIR "/" FILE "\", 0, " SIZE "\n.balign 4\n.text\n");        \
    extern "C" const signed char NAME[];
#define TEXT_(X) #X
#define TEXT(X) TEXT_(X)
FILE_AT(images, "inputs.bin", TEXT(IMAGES) " * " TEXT(K))
FILE_AT(expected, "expected.bin", TEXT(IMAGES) " * " TEXT(N))
FILE_AT(labels, "labels.bin", TEXT(IMAGES))
FILE_AT(weights0, "weights0.bin", TEXT(W0))
FILE_AT(weights1, "weights1.bin", TEXT(W1))
FILE_AT(thresholds0, "thresholds0.bin", "1024")
FILE_AT(thresholds1, "thresholds1.bin", "1024")

static const int stride = (N + 3) / 4 * 4;                                  // an answer starts at a multiple of 4
static signed char *const answers = (signed char *)(MAIN_RAM_BASE + 0x700000); // behind the program

static uint32_t now() { // counts down at the system clock
    timer0_update_value_write(1);
    return timer0_value_read();
}
static uint32_t run() {
    onnx_model_start_write(1);
    uint32_t status;
    while ((status = onnx_model_status_read()) == 0) {}
    return status;
}
static bool equal(const signed char *p, const signed char *q) {
    for (int i = 0; i < N; i++)
        if (p[i] != q[i]) return false;
    return true;
}

extern "C" void hellocpp(void);
void hellocpp(void) {
    timer0_en_write(0);
    timer0_reload_write(~0u);
    timer0_load_write(~0u);
    timer0_en_write(1);
    // The tables: with the first image, and they stay.
#define TABLE(P, FROM, SIZE) onnx_model_dma_##P##_base_write((uint32_t)FROM), onnx_model_dma_##P##_load_write(SIZE)
    TABLE(w0, weights0, W0), TABLE(t0, thresholds0, 1024), TABLE(w1, weights1, W1), TABLE(t1, thresholds1, 1024);
    TABLE(x, images, K);
    onnx_model_dma_y_base_write((uint32_t)answers), onnx_model_dma_y_store_write(N);
    uint32_t t0 = now();
    uint32_t status = run();
    uint32_t first = t0 - now();
    onnx_model_dma_w0_load_write(0), onnx_model_dma_t0_load_write(0);
    onnx_model_dma_w1_load_write(0), onnx_model_dma_t1_load_write(0);

    uart_sync(); // its interrupts would be in the time
    uint32_t t1 = now();
    int stopped = status != 1;
    for (int i = 0; i < IMAGES; i++) {
        onnx_model_dma_x_base_write((uint32_t)&images[i * K]);
        onnx_model_dma_y_base_write((uint32_t)&answers[i * stride]);
        stopped += run() != 1;
    }
    uint32_t all = t1 - now(), kernel = onnx_model_cycles_read();
    flush_cpu_dcache();
    int wrong = 0, right = 0;
    for (int i = 0; i < IMAGES; i++) {
        const signed char *y = &answers[i * stride];
        wrong += !equal(y, &expected[i * N]);
        int best = 0;
        for (int j = 1; j < N; j++)
            if (y[j] > y[best]) best = j;
        right += best == labels[i];
    }

    // The same C++ on the CPU, with the weights in the order of the kernel.
    static signed char h[H0], y[N];
    uint32_t t2 = now();
    onnx_model(images, weights0, (const int *)thresholds0, weights1, (const int *)thresholds1, h, y);
    uint32_t cpu = t2 - now();
    bool ok = stopped == 0 && wrong == 0 && equal(y, expected);
    printf("%s: %d images, %d answers not onnxruntime's, %d runs with an error, %d digits right\n", ok ? "ok" : "FAIL", IMAGES, wrong,
           stopped, right);
    printf("digits: %lu cycles an image from the SDRAM and back, %lu of them the kernel; %lu for the first with the tables; the CPU %lu\n",
           (unsigned long)(all / IMAGES), (unsigned long)kernel, (unsigned long)first, (unsigned long)cpu);
    printf("%s\nEND" RUN "\n", ok ? "TEST PASSED" : "TEST FAILED");
    for (;;) {}
}
