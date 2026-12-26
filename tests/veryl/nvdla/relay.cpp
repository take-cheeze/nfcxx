// The runs of driver.h's prepare_relay() and prepare_stream() for random layers, without the module: what a run reads has to be what it needs, no load
// may write what the run before it reads, and each output is stored once. run.sh makes REGISTERS, empty functions in place of the SoC's.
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

// Of two layers line by line. What is in the input's memory is a word of the SDRAM or, made by a run, of a's output: BETWEEN and its place there.
static int errors(const Layer &a, const Layer &b, const Stream &p, bool in_place, Chain &chain) {
    enum : uint32_t { BETWEEN = 0x5000000, WEIGHT_B = 0x2800000, OPERAND_B = 0x3800000 };
    std::vector<uint32_t> feature(FEATURES / 4), weight(WEIGHTS / 4), operand(OPERANDS / 2);
    std::vector<bool> gone(a.in_bytes() / 4); // words of a's input that b's output has written over
    std::vector<int> stored(b.w * b.h * b.kernels() / 8);
    const int w = a.w, h = a.h;
    const uint32_t out = in_place ? FEATURE : OUT;
    Run last = {}, before = {}; // the store of a run goes on until the next one ends
    int count = 0;
    // Which words of the input's memory a run reads, those outside of the input's columns left out: which, surface, line and column of what it reads.
    const auto reads = [&](const Run &r, auto to) {
        const bool first = r.arg_depthwise;
        for (uint32_t s = 0; s < (first ? r.arg_kernels / 8 : r.arg_atoms); s++) for (int y = first ? r.arg_top : 0; y < (int)(first ? r.arg_top + r.arg_h : 1); y++)
            for (int x = 0; x < w; x++) for (int half = 0; half < 2; half++)
                to((((int)r.arg_corner + (first ? (int)r.arg_left : 0) + (int)(s * r.arg_surface) + y * (int)r.arg_line + x) * 2 + half) & RING, s, y - (first ? r.arg_top : 0), x, half);
    };
    int line = 0; // of the output
    prepare_stream(a, b, p, (const int8_t *)(uintptr_t)FEATURE, (const int8_t *)(uintptr_t)WEIGHT, (const int16_t *)(uintptr_t)OPERAND, (const int8_t *)(uintptr_t)WEIGHT_B,
                   (const int16_t *)(uintptr_t)OPERAND_B, (int8_t *)(uintptr_t)out, [&](const Run &r) {
        std::vector<bool> busy(feature.size());
        if (last.arg_kernels && (last.dma_out_into || last.dma_out_store)) // what one that only loads makes is not used
            reads(last, [&](uint32_t word, int, int, int, int) { busy[word] = true; });
        count += r.dma_feature_load && last.dma_out_into; // both would write the input's memory
        uint32_t at = r.dma_feature_at;
        for (uint32_t block = 0; r.dma_feature_load && block <= r.dma_feature_more; block++) for (uint32_t i = 0; i < r.dma_feature_load; i += 4, at++) {
            feature[at & RING] = r.dma_feature_base + block * r.dma_feature_stride + i;
            count += busy[at & RING] || gone[(feature[at & RING] - FEATURE) / 4];
        }
        for (uint32_t i = 0; i < r.dma_weight_load; i += 4) weight[r.dma_weight_at + i / 4] = r.dma_weight_base + i;
        for (uint32_t i = 0; i < r.dma_operand_load; i += 4) operand[r.dma_operand_at + i / 4] = r.dma_operand_base + i;
        const bool first = r.arg_depthwise;
        if (!first || r.dma_out_into) { // not one that only loads
            const Layer &l = first ? a : b;
            uint32_t of = 0;                                                                             // the group that it begins with
            if (first) of = (weight[r.arg_weight_row * (ROW / 4)] - WEIGHT) / (8 * a.kernel_bytes());
            const int from = line - a.top > 0 ? line - a.top : 0, to = line - a.top + a.kh < h ? line - a.top + a.kh : h;
            count += first && ((int)r.arg_h != to - from || (int)r.arg_top != from - (line - a.top));
            reads(r, [&](uint32_t word, int s, int y, int x, int half) {
                count += feature[word] != (first ? FEATURE + (((of + s) * h + from + y) * w + x) * 8 + half * 4 : BETWEEN + ((s * h + line) * w + x) * 8 + half * 4);
            });
            for (uint32_t i = 0; i < r.arg_kernels * l.kernel_bytes(); i += 4)
                count += weight[r.arg_weight_row * (ROW / 4) + i / 4] != (first ? WEIGHT : WEIGHT_B) + of * 8 * l.kernel_bytes() + i;
            for (uint32_t i = 0; i < r.arg_kernels; i++) count += operand[r.arg_first_kernel + i] != (first ? OPERAND : OPERAND_B) + (of * 8 + i) * 4;
            if (first) { // its output, which may not lie on what it reads itself
                std::vector<bool> own(feature.size());
                reads(r, [&](uint32_t word, int, int, int, int) { own[word] = true; });
                count += (r.arg_kernels / 8 - 1) * r.arg_out_surface * 8 + l.sums() * 8 > OUTS;
                for (uint32_t s = 0; s < r.arg_kernels / 8; s++) for (int i = 0; i < w * 2; i++) {
                    const uint32_t word = (r.dma_out_into / 2 + s * r.arg_out_surface * 2 + i) & RING;
                    count += own[word], feature[word] = BETWEEN + ((of + s) * h + line) * w * 8 + i * 4;
                }
            } else {
                count += (int)r.dma_out_base != (int)out + line * w * 8 || r.arg_first_out != r.dma_out_at * 4 || r.dma_out_store != (uint32_t)w * 8 || (int)r.arg_kernels != b.kernels();
                count += before.dma_out_store && before.dma_out_at == r.dma_out_at;
                for (uint32_t s = 0; s <= r.dma_out_more; s++) for (int i = 0; i < w; i++) {
                    stored[(s * h + line) * w + i]++;
                    const uint32_t word = (s * h + line) * w * 2 + i * 2;
                    if (in_place && word + 1 < gone.size()) gone[word] = gone[word + 1] = true; // the soonest that it can be
                }
                line++, before = r;
            }
        }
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
    int pairs = 0;
    for (int i = 0; pairs < 300; i++) {
        random_state = 5 + i * 0x9e3779b9u;
        const int w = pick(1, 224), h = pick(3, 30), k = pick(1, 64);
        Layer a{w, h, k, k, pick(1, 5), pick(1, 5), 1, 1};
        a.left = pick(0, a.kw - 1), a.right = a.kw - 1 - a.left, a.top = pick(0, a.kh - 1), a.bottom = a.kh - 1 - a.top, a.depthwise = true, a.max = pick(0, 3) == 0;
        const Layer b{w, h, k, pick(1, 64), 1, 1, 1, 1};
        const Stream p = stream(a, b);
        if (!p.line) continue;
        pairs++;
        if (const int count = errors(a, b, p, pick(0, 1), chain))
            return std::printf("FAIL: %dx%dx%d, %dx%d, to %d: %d words are wrong\n", w, h, k, a.kw, a.kh, b.k, count), 1;
    }
    std::printf("ok: %d layers whose groups of kernels relieve one another, %d pairs line by line\n", layers, pairs);
}
