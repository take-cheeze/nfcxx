// The kernels of tests/veryl/hls on the board (or its simulation) against the same source built by the host compiler.
// -DKERNEL=N picks one (6: dot built with --depth=32, which must stop with o_error); the bitstream has to be the one of that kernel.
#include "link.h"
#define pipe kernel_pipe // unistd.h has a pipe()
#include "../hls/clip.cpp"
#include "../hls/dot.cpp"
#include "../hls/fir.cpp"
#include "../hls/matmul.cpp"
#include "../hls/mix.cpp"
#include "../hls/pipe.cpp"

template <class T> void fill(T (&a)[64], int range = 0) {
    for (T &v : a) v = range ? std::rand() % (2 * range + 1) - range : std::rand();
}

// One call on random data: true if the board's memories and result equal the host's.
static bool trial(Board &b, int t) {
    int32_t want = 0, got = 0;
    int32_t hw[64], sw[64];
#if KERNEL == 0 || KERNEL == 6
    int16_t x[64], y[64];
    fill(x), fill(y);
    b.store(0, x, 64), b.store(1, y, 64);
    want = dot(x, y);
    return b.go(&got) == 1 && got == want;
#elif KERNEL == 1
    int32_t limit = std::rand() % 1000;
    fill(sw, 1000);
    b.store(0, sw, 64), b.scalar(0, limit);
    want = clip(sw, limit);
    if (b.go(&got) != 1) return false;
    b.load(0, hw, 64);
#elif KERNEL == 2
    int32_t idx[64];
    fill(sw, 1000), fill(idx);
    b.store(0, sw, 64), b.store(1, idx, 64);
    want = mix(sw, idx);
    if (b.go(&got) != 1) return false;
    b.load(0, hw, 64);
#elif KERNEL == 3 || KERNEL == 4
    int16_t x[64], y[64];
    fill(x), fill(y), fill(sw);
    b.store(0, x, 64), b.store(1, y, 64), b.store(2, sw, 64);
    KERNEL == 3 ? fir(x, y, sw) : matmul(x, y, sw);
    if (b.go() != 1) return false;
    b.load(2, hw, 64);
#else
    int32_t idx[64], v[64], n = t < 5 ? t : t == 5 ? 64 : std::rand() % 65;
    fill(idx), fill(v, 1000), fill(sw);
    b.store(0, idx, 64), b.store(1, v, 64), b.store(2, sw, 64), b.scalar(0, n);
    want = kernel_pipe(idx, v, sw, n);
    if (b.go(&got) != 1) return false;
    b.load(2, hw, 64);
#endif
    return got == want && !std::memcmp(hw, sw, sizeof hw);
}

int main(int argc, char **argv) {
    static const char *const names[] = {"dot", "clip", "mix", "fir", "matmul", "pipe", "trap"};
    int trials = std::atoi(argv[1]);
    Board b(argc > 2 ? argv[2] : "");
    std::srand(KERNEL + 1);
#if KERNEL == 6
    int32_t none;
    if (b.go(&none) != 2) fail("an index outside the memory did not raise o_error");
    b.ping();
    std::puts("ok: trap, out of range index raises o_error");
    return 0;
#endif
#if KERNEL == 2
    // Stopped by a byte sent while it runs (a byte takes 270 cycles, the kernel 1021), it must work again below.
    int32_t ignored;
    if (b.go(&ignored, true) != 3) fail("mix was not stopped");
#endif
    for (int t = 0; t < trials; t++)
        if (!trial(b, t)) fail(std::string(names[KERNEL]) + " trial " + std::to_string(t));
    std::printf("ok: %s, %d trials, %u cycles in the last\n", names[KERNEL], trials, b.cycles);
}
