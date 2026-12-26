// The runs of driver.h's prepare_relay() for random layers, without the module: what a run reads has to be what it needs, no load may write what
// the run before it reads, and each output is stored once. run.sh makes REGISTERS, empty functions in place of the SoC's.
#include REGISTERS
#define LAYERS 0
#include "layers.h"
#include <cstdio>
#include <vector>

enum : uint32_t { FEATURE = 0x1000000, WEIGHT = 0x2000000, OPERAND = 0x3000000, OUT = 0x4000000 }; // in the SDRAM
static const uint32_t RING = FEATURES / 4 - 1;

template <typename To> static void words_read(const Run &r, To to) { // of the input's memory, and which
    for (uint32_t a = 0; a < r.arg_atoms; a++) for (uint32_t y = 0; y < r.arg_h; y++) for (uint32_t x = 0; x < r.arg_w; x++) for (uint32_t half = 0; half < 2; half++)
        to(((r.arg_corner + a * r.arg_surface + y * r.arg_line + x) * 2 + half) & RING, a, y, x, half);
}

static int errors(const Layer &l, const Relay &p, Chain &chain) {
    // Which word of the SDRAM is in each of the module's memories.
    std::vector<uint32_t> feature(FEATURES / 4), weight(WEIGHTS / 4), operand(OPERANDS / 2);
    std::vector<int> stored(l.w * l.h * l.kernels() / 8);
    const uint32_t size = 8 * l.kernel_bytes();
    Run last = {}; // reads nothing
    int count = 0;
    prepare_relay(l, p, (const int8_t *)(uintptr_t)FEATURE, (const int8_t *)(uintptr_t)WEIGHT, (const int16_t *)(uintptr_t)OPERAND, (int8_t *)(uintptr_t)OUT, [&](const Run &r) {
        std::vector<bool> busy(feature.size());
        words_read(last, [&](uint32_t word, int, int, int, int) { busy[word] = true; });
        const auto meets = [](uint32_t a, uint32_t some, uint32_t b, uint32_t more) { return a < b + more && b < a + some; };
        if (last.arg_kernels) {
            count += meets(r.dma_out_at, r.dma_out_store / 4, last.dma_out_at, last.dma_out_store / 4);
            count += meets(r.dma_weight_at, r.dma_weight_load / 4, last.arg_weight_row * (ROW / 4), size / 4);
            count += meets(r.dma_operand_at, r.dma_operand_load / 4, last.arg_first_kernel, 8);
        }
        uint32_t at = r.dma_feature_at;
        for (uint32_t block = 0; r.dma_feature_load && block <= r.dma_feature_more; block++) for (uint32_t i = 0; i < r.dma_feature_load; i += 4, at++)
            count += busy[at & RING], feature[at & RING] = r.dma_feature_base + block * r.dma_feature_stride + i;
        if (r.dma_weight_at * 4 + r.dma_weight_load > WEIGHTS || r.dma_operand_at * 4 + r.dma_operand_load > OPERANDS * 2) { count++; return; }
        for (uint32_t i = 0; i < r.dma_weight_load; i += 4) weight[r.dma_weight_at + i / 4] = r.dma_weight_base + i;
        for (uint32_t i = 0; i < r.dma_operand_load; i += 4) operand[r.dma_operand_at + i / 4] = r.dma_operand_base + i;
        const uint32_t atom = (r.dma_out_base - OUT) / 8, group = atom / (l.w * l.h), line = atom % (l.w * l.h) / l.w;
        words_read(r, [&](uint32_t word, int a, int y, int x, int half) { count += feature[word] != FEATURE + ((a * l.h + line + y) * l.w + x) * 8 + half * 4; });
        for (uint32_t i = 0; i < size; i += 4) count += weight[r.arg_weight_row * (ROW / 4) + i / 4] != WEIGHT + group * size + i;
        for (uint32_t i = 0; i < 8; i++) count += operand[r.arg_first_kernel + i] != OPERAND + (group * 8 + i) * 4;
        for (uint32_t i = 0; i < r.arg_oh * l.w; i++) stored[atom + i]++;
        count += (int)r.arg_atoms != l.surfaces() || r.dma_out_store != r.arg_oh * l.w * 8 || r.arg_first_out != r.dma_out_at * 4;
        last = r;
    }, &chain);
    for (int times : stored) count += times != 1;
    return count;
}

int main() {
    int layers = 0;
    Chain chain; // each begins in the one before
    for (int i = 0; layers < 500; i++) {
        random_state = 1 + i * 0x9e3779b9u;
        const Layer l{pick(1, 30), pick(2, 30), pick(9, 1100), pick(8, 400), 1, 1, 1, 1};
        const Relay p = relay(l);
        if (!p.lines || l.in_bytes() > 1 << 20) continue;
        layers++;
        if (const int count = errors(l, p, chain)) return std::printf("FAIL: %dx%dx%d to %d: %d words are wrong\n", l.w, l.h, l.c, l.k, count), 1;
    }
    std::printf("ok: %d layers whose groups of kernels relieve one another\n", layers);
}
