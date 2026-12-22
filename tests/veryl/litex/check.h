// Three kernels in the SoC of soc.py against the same source built by the compiler of this program. The simulation and the
// firmware share it: each gives `store`, `load`, `run` and `report`, and for the kernel's own copies `place` (the address
// in the SoC's memory of an array, slot being where to put it if it is not there), `fetch` (what the SoC's memory has
// there now), `DMA` (the register of a kernel's port) and `event` (whether matmul raised its interrupt since the last call).
#include <stdint.h>
#include <string.h>
#define pipe kernel_pipe // unistd.h has a pipe()
#include "../hls/dot.cpp"
#include "../hls/matmul.cpp"
#include "../hls/pipe.cpp"
#include "../hls/wide.cpp"

static uint32_t seed = 1;
static uint32_t random32() {
    seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
    return seed;
}
template <class T> static void fill(T (&a)[64]) {
    for (T &v : a) v = (T)(random32() >> 7);
}
static bool same(const int32_t *p, const int32_t *q) { // LiteX's C library has no memcmp
    for (int i = 0; i < 64; i++)
        if (p[i] != q[i]) return false;
    return true;
}

static int16_t a[64], b[64];
static int32_t x[64], y[64], hw[64], sw[64];

static bool check_matmul() {
    fill(a), fill(b);
    store(MATMUL_A_BASE, a, sizeof a), store(MATMUL_B_BASE, b, sizeof b);
    if (run(MATMUL) != 1) return false;
    load(hw, MATMUL_C_BASE, sizeof hw);
    matmul(a, b, sw);
    return same(hw, sw);
}

static bool check_pipe(int32_t n) {
    fill(x), fill(y), fill(sw);
    for (int32_t &v : y) v %= 1000;
    store(PIPE_IDX_BASE, x, sizeof x), store(PIPE_T_BASE, y, sizeof y), store(PIPE_OUT_BASE, sw, sizeof sw);
    set(PIPE_N, n);
    if (run(PIPE) != 1) return false;
    load(hw, PIPE_OUT_BASE, sizeof hw);
    return (int32_t)result(PIPE_RESULT) == kernel_pipe(x, y, sw, n) && same(hw, sw);
}

static const int32_t untouched = 0x5a5a5a5a;
static void clear(int32_t (&to)[64]) {
    for (int32_t &v : to) v = untouched;
}

// The kernel copies a and b from the SoC's memory and c back to it.
static bool check_dma() {
    fill(a), fill(b), clear(hw);
    set(DMA(matmul, a, base), place(0, a, sizeof a)), set(DMA(matmul, a, load), sizeof a);
    set(DMA(matmul, b, base), place(1, b, sizeof b)), set(DMA(matmul, b, load), sizeof b);
    uint32_t c = place(2, hw, sizeof hw);
    set(DMA(matmul, c, base), c), set(DMA(matmul, c, store), sizeof hw);
    event(); // of the runs before this
    if (run(MATMUL) != 1 || !event() || event()) return false;
    fetch(hw, c, sizeof hw);
    matmul(a, b, sw);
    if (!same(hw, sw)) return false;
    // 6 bytes of c: the rest of the memory stays
    clear(hw);
    place(2, hw, sizeof hw);
    set(DMA(matmul, c, store), 6);
    if (run(MATMUL) != 1 || !event()) return false;
    fetch(hw, c, sizeof hw);
    for (int i = 6; i < (int)sizeof sw; i++) ((uint8_t *)sw)[i] = (uint8_t)untouched;
    if (!same(hw, sw)) return false;
    // a copy to where the bus refuses it: the kernel's own memory, which is not the bus's during a run
    set(DMA(matmul, c, base), MATMUL_C_BASE);
    bool refused = run(MATMUL) == 3 && event();
    set(DMA(matmul, a, load), 0), set(DMA(matmul, b, load), 0), set(DMA(matmul, c, store), 0);
    return refused;
}

#ifdef WIDE // ports of several elements: the same C arrays for the bus
static bool check_wide() {
    fill(a), fill(b);
    store(MATVEC_A_BASE, a, sizeof a), store(MATVEC_X_BASE, b, 16);
    if (run(MATVEC) != 1) return false;
    memset(hw, 0, sizeof hw), memset(sw, 0, sizeof sw);
    load(hw, MATVEC_Y_BASE, 32);
    matvec(a, b, sw);
    if (!same(hw, sw)) return false;
    // and for the kernel's copies
    fill(a), fill(b), clear(hw);
    set(DMA(matvec, a, base), place(0, a, sizeof a)), set(DMA(matvec, a, load), sizeof a);
    set(DMA(matvec, x, base), place(1, b, 16)), set(DMA(matvec, x, load), 16);
    uint32_t y = place(2, hw, sizeof hw);
    set(DMA(matvec, y, base), y), set(DMA(matvec, y, store), 32);
    if (run(MATVEC) != 1) return false;
    fetch(hw, y, sizeof hw);
    clear(sw);
    matvec(a, b, sw);
    set(DMA(matvec, a, load), 0), set(DMA(matvec, x, load), 0), set(DMA(matvec, y, store), 0);
    return same(hw, sw);
}
#else
static bool check_wide() { return true; }
#endif

// Bytes and halves of a word one at a time: a store changes only what it names.
static bool check_bytes() {
    fill(x);
    store(PIPE_T_BASE, x, sizeof x);
    for (int i = 0; i < 64; i += 3) {
        uint8_t v = random32();
        ((uint8_t *)x)[i * 4 + i % 4] = v;
        store(PIPE_T_BASE + i * 4 + i % 4, &v, 1);
        uint16_t h = random32();
        memcpy((uint8_t *)x + (i ^ 1) * 4 + i % 2 * 2, &h, 2);
        store(PIPE_T_BASE + (i ^ 1) * 4 + i % 2 * 2, &h, 2);
    }
    load(hw, PIPE_T_BASE, sizeof hw);
    return same(hw, x);
}

// dot has a 32-element memory here (--depth=32), and reads 64.
static bool check_trap() { return run(DOT) == 2 && run(DOT) == 2; }

static bool check_all(int trials) {
    for (int t = 0; t < trials; t++) {
        if (!check_matmul()) return report("FAIL: matmul", t), false;
        if (!check_dma()) return report("FAIL: matmul with the kernel's copies", t), false;
        if (!check_pipe(t < 5 ? t : t == 5 ? 64 : (int)(random32() % 65))) return report("FAIL: pipe", t), false;
        if (!check_wide()) return report("FAIL: matvec", t), false;
        if (!check_bytes()) return report("FAIL: byte writes", t), false;
        if (!check_trap()) return report("FAIL: the out of range index did not raise an error", t), false;
    }
    report("ok: matmul, its own copies, pipe, byte writes and the error of dot, trials", trials);
    return true;
}
