// The convolution against a naive one on plain [channel][row][column] arrays. Only pack_* and the output's lookup know the
// memory layouts. With -DNATIVE the same cases run on the C++ itself, compiled for the host, which is quicker.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#ifdef NATIVE
extern "C" void conv(const int8_t *, const int8_t *, const int16_t *, int8_t *, int16_t w, int16_t h, int16_t line, int16_t surface,
                     int16_t atoms, int16_t kernels, int16_t kw, int16_t kh, int16_t sx, int16_t sy, int16_t left, int16_t top, int16_t ow,
                     int16_t oh, int16_t out_surface, int8_t pad, uint8_t clip, uint8_t bias_shift, uint8_t shift, bool relu, int16_t weight_row, bool depthwise, bool max, int16_t step_row, int16_t corner,
                     int16_t first_kernel, int16_t first_out, bool wide, uint8_t slide, int16_t second);
#else
#include "Vhls_conv.h"
#include "../hls/tb.h"
#endif
#ifndef KERNELS
#define KERNELS 1
#endif
#define ROW (KERNELS == 4 ? 64 : 8 * KERNELS) // bytes of a row of the weights

// With room behind each: a changed conv.cpp may read and write there, and has to be found by its output.
static struct {
    int8_t feature[4096], behind_feature[1 << 16], weight[WEIGHTS], behind_weight[1 << 17], out[4096], behind_out[1 << 16];
    int16_t operand[128], behind_operand[1 << 15];
} memories;
static auto &feature = memories.feature;
static auto &weight = memories.weight;
static auto &out = memories.out;
static auto &operand = memories.operand;
static std::mt19937 rng(1);
static int pick(int low, int high) { return std::uniform_int_distribution<int>(low, high)(rng); }

struct Layer {
    int w, h, c, k, kw, kh, sx, sy, left, right, top, bottom, pad, clip, bias_shift, shift;
    bool relu;
    int line_gap, surface_gap; // atoms between lines and between surfaces
    int weight_row;            // where the weights begin
    bool image;                // driver.h's: an atom ends with its pixel and has those before it in the padded line in front
    int first_kernel, first_out, first_atom; // where the operands, the output and the input begin
    bool depthwise, max;       // c == k; the maximum of the products and not their sum
    bool wide;                 // 8 kernels a step, for sums of at least 2
    bool slide;                // a row of a depthwise kernel of 3x3 a step, for each column of the input
    bool two;                  // with slide and a stride of 1 along the height: two lines of the output at a time
    int runs_oh() const { return two ? (oh() + 1) / 2 : oh(); }         // of the module's outer loop
    int out_lines() const { return two ? (oh() + 1) / 2 * 2 : oh(); }   // that it writes: one behind the output if that has an odd number
    int rows() const { return two ? 4 : kh; }
    int line_step() const { return line() * (two ? 2 : sy); }
    int second() const { return two ? ow() * 8 + 8 : 0; }
    int pixels() const { return 8 / c; }
    int line() const { return (image ? left + w + right : w) + line_gap; }
    int surface() const { return image ? -pixels() : h * line() + surface_gap; }
    int feature_atoms() const { return image ? h * line() : surface() * ((c + 7) / 8); }
    int corner() const { return first_atom - (top * line()) - (image ? 1 - kw : left); }
    int columns() const { return image || slide ? 1 : kw; }
    int sums() const { return slide ? (ow() - 1) * sx + 3 : ow(); } // of a line
    int ow() const { return (left + w + right - kw) / sx + 1; }
    int oh() const { return (top + h + bottom - kh) / sy + 1; }
    int atoms() const { return image ? (kw + pixels() - 1) / pixels() : depthwise ? 1 : (c + 7) / 8; }
    int kernels() const { return (k + at_once() - 1) / at_once() * at_once(); }
    int at_once() const { return wide ? 8 : KERNELS; }
    int in_group(int group) const { return std::min(8, kernels() - group); }
    // Of 8 bytes, for each step of a group's kernels. With 4 kernels at a time a row has 8, and without wide the last 4 are not used.
    int slots(int group) const { return KERNELS == 4 ? (wide ? 8 : in_group(group) * 2) : in_group(group); }
    int kernel_of(int group, int slot) const { return KERNELS != 4 || wide ? slot : (slot - group) % 8 < 4 ? group + (slot - group) / 8 * 4 + (slot - group) % 8 : -1; }
    long steps() const { return (long)kernels() / at_once() * sums() * runs_oh() * columns() * rows() * atoms(); }
    bool fits() const {
        return left + w + right >= kw && top + h + bottom >= kh && feature_atoms() * 8 <= (int)sizeof feature &&
               columns() * rows() * atoms() * (kernels() / at_once()) * ROW + weight_row * ROW <= (int)sizeof weight && first_out + ow() * out_lines() * ((k + 7) / 8) * 8 <= (int)sizeof out &&
               first_kernel + kernels() <= (int)(sizeof operand / 4) &&
               steps() <= 40000;
    }
};
static long seen_high, seen_low, seen_tie, seen_negative_tie, seen_wide_high, seen_wide_low, seen_relu, cases, wide_cases, wide8_cases, slide_cases, two_cases, total_steps, total_cycles, total_macs;
static long overhead = -1;

// v / 2**n to nearest, halves away from zero.
static int64_t divide(int64_t v, int n) {
    const int64_t d = (int64_t)1 << n;
    int64_t q = v / d, rest = v % d;
    if (2 * std::abs(rest) == d) (v < 0 ? seen_negative_tie : seen_tie)++;
    if (2 * std::abs(rest) >= d) q += v < 0 ? -1 : 1;
    return q;
}
static int64_t limit(int64_t v, int64_t low, int64_t high, long &below, long &above) {
    if (v < low) return below++, low;
    if (v > high) return above++, high;
    return v;
}

static long call(const Layer &l) {
#ifdef NATIVE
    conv(feature, weight, operand, out, l.image ? l.left + l.w + l.right : l.w, l.h, l.line(), l.surface(), l.atoms(), l.kernels(),
         l.columns(), l.rows(), l.slide ? 1 : l.sx, l.two ? 2 : l.sy, l.image ? 1 - l.kw : l.left, l.top,
         l.sums(), l.runs_oh(), l.ow() * l.out_lines(), l.pad, l.clip, l.bias_shift, l.shift, l.relu, l.weight_row, l.depthwise, l.max,
         l.line_step(), l.corner(), l.first_kernel, l.first_out, l.wide, l.slide ? l.sx : 0, l.second());
    return l.steps() + l.wide + l.two;
#else
    static Vhls_conv dut;
    static bool started = false;
    if (!started) reset(dut), started = true;
    dut.i_w = l.image ? l.left + l.w + l.right : l.w, dut.i_h = l.h, dut.i_atoms = l.atoms(), dut.i_kernels = l.kernels(), dut.i_kw = l.columns(), dut.i_kh = l.rows();
    dut.i_line = l.line(), dut.i_surface = l.surface(), dut.i_out_surface = l.ow() * l.out_lines();
    dut.i_sx = l.slide ? 1 : l.sx, dut.i_sy = l.two ? 2 : l.sy, dut.i_left = l.image ? 1 - l.kw : l.left, dut.i_top = l.top, dut.i_ow = l.sums(), dut.i_oh = l.runs_oh();
    dut.i_pad = l.pad, dut.i_clip = l.clip, dut.i_bias_shift = l.bias_shift, dut.i_shift = l.shift, dut.i_relu = l.relu, dut.i_weight_row = l.weight_row;
    dut.i_depthwise = l.depthwise, dut.i_max = l.max, dut.i_step_row = l.line_step(), dut.i_corner = l.corner();
    dut.i_first_kernel = l.first_kernel, dut.i_first_out = l.first_out, dut.i_wide = l.wide;
    dut.i_slide = l.slide ? l.sx : 0, dut.i_second = l.second();
    const long cycles = run(dut, [&] {
        const int f = dut.o_feature_addr * 8, w = dut.o_weight_addr * ROW, p = dut.o_operand_addr * 2 * KERNELS;
        for (int n = 0; n < KERNELS; n++)
            if (dut.o_out_we >> n & 1) out[dut.o_out_addr * KERNELS + n] = dut.o_out_wdata >> 8 * n;
        return [=] {
            __builtin_memcpy(&dut.i_feature_rdata, feature + f, 8);
            __builtin_memcpy(&dut.i_weight_rdata, weight + w, ROW);
            __builtin_memcpy(&dut.i_operand_rdata, operand + p, 4 * KERNELS);
        };
    });
    if (dut.o_error) std::puts("FAIL: o_error"), std::exit(1);
    return cycles;
#endif
}

static void check(const Layer &l, int size) { // size: of the inputs' values
    std::vector<int8_t> x(l.c * l.h * l.w), wt(l.k * l.c * l.kh * l.kw);
    std::vector<int> bias(l.k), scale(l.k);
    for (auto &v : x) v = size == 128 && pick(0, 3) ? -128 : pick(-size, size - 1);
    for (auto &v : wt) v = size == 128 && pick(0, 3) ? -size : pick(-size, size - 1);
    const int kind = pick(0, 3);
    for (int k = 0; k < l.k; k++) {
        bias[k] = kind == 3 ? (pick(0, 1) ? 32767 : -32768) : pick(-300, 300);
        scale[k] = kind == 0 ? 1 : kind == 1 ? pick(-4, 4) : kind == 2 ? pick(1, 32767) : pick(-32768, 32767);
    }
    // Everything the layouts leave open has junk in it.
    for (auto &v : feature) v = pick(-128, 127);
    for (auto &v : weight) v = pick(-128, 127);
    for (auto &v : out) v = 99;
    for (auto &v : operand) v = pick(-32768, 32767);
    for (int c = 0; c < l.c; c++)
        for (int y = 0; y < l.h; y++)
            for (int i = 0; !l.image && i < l.w; i++) feature[(l.first_atom + c / 8 * l.surface() + y * l.line() + i) % 512 * 8 + c % 8] = x[(c * l.h + y) * l.w + i];
    for (int y = 0; l.image && y < l.h; y++)
        for (int i = 0; i < l.left + l.w + l.right; i++)
            for (int b = 0; b < 8; b++) {
                const int j = i - (7 - b) / l.c - l.left, c = l.c - 1 - (7 - b) % l.c;
                if (j >= -l.left) feature[(l.first_atom + y * l.line() + i) % 512 * 8 + b] = j >= 0 && j < l.w ? x[(c * l.h + y) * l.w + j] : l.pad;
            }
    int8_t *p = weight + l.weight_row * ROW;
    for (int group = 0; group < l.kernels(); group += 8)
        for (int a = 0; a < l.atoms(); a++)
            for (int r = 0; r < l.rows(); r++)
                for (int s = 0; s < l.columns(); s++)
                    for (int slot = group; slot < group + l.slots(group); slot++)
                        for (int b = 0; b < 8; b++) {
                            const bool own = l.wide && l.depthwise; // a kernel's weights of this step begin its slot, the last column first
                            const int k = l.kernel_of(group, slot);
                            const int c = l.image ? l.c - 1 - (7 - b) % l.c : a * 8 + b, back = (7 - b) / l.c;
                            const int column = l.image ? l.kw - 1 - a * l.pixels() - back : l.slide ? 2 - b : s;
                            const bool there = k >= 0 && k < l.k && (l.image ? back < l.pixels() && column >= 0 : own ? b < (l.slide ? 3 : 1) : l.depthwise ? b == k % 8 : c < l.c);
                            // of two lines the upper one's weights are first, the lower one's in the slot's other half and a row further down
                            const int of = b % 4, row = r - b / 4;
                            if (l.two) *p++ = k < l.k && of < 3 && row >= 0 && row < 3 ? wt[((k * l.c + k) * 3 + row) * 3 + 2 - of] : 0;
                            else if (k < 0) p++; // junk, it is not read
                            else *p++ = there ? wt[((k * l.c + (l.depthwise ? k : c)) * l.kh + r) * l.kw + column] : 0;
                        }
    for (int k = 0; k < l.k; k++) operand[2 * (l.first_kernel + k)] = bias[k], operand[2 * (l.first_kernel + k) + 1] = scale[k];

    const long cycles = call(l);
    const int ow = l.ow(), oh = l.oh();
    for (int k = 0; k < l.k; k++)
        for (int oy = 0; oy < oh; oy++)
            for (int ox = 0; ox < ow; ox++) {
                int64_t sum = l.max ? INT32_MIN : 0;
                for (int c = l.depthwise ? k : 0; c < (l.depthwise ? k + 1 : l.c); c++)
                    for (int r = 0; r < l.kh; r++)
                        for (int s = 0; s < l.kw; s++) {
                            const int y = oy * l.sy - l.top + r, i = ox * l.sx - l.left + s;
                            const bool in = y >= 0 && y < l.h && i >= 0 && i < l.w;
                            const int product = (in ? x[(c * l.h + y) * l.w + i] : l.pad) * wt[((k * l.c + c) * l.kh + r) * l.kw + s];
                            sum = l.max ? std::max<int64_t>(sum, product) : sum + product;
                        }
                int64_t v = divide(sum, l.clip) + bias[k] * ((int64_t)1 << l.bias_shift);
                v = limit(v, INT32_MIN, INT32_MAX, seen_wide_low, seen_wide_high);
                v = divide(v * scale[k], l.shift);
                if (l.relu && v < 0) v = 0, seen_relu++;
                v = limit(v, -128, 127, seen_low, seen_high);
                const int got = out[l.first_out + ((k / 8 * l.out_lines() + oy) * ow + ox) * 8 + k % 8];
                if (got != v) {
                    std::printf("FAIL: %dx%dx%d, %d kernels %dx%d, stride %d %d, pad %d %d %d %d, clip %d bias << %d shift %d relu %d, gaps %d %d, image %d, depthwise %d, max %d, wide %d: "
                                "out[%d][%d][%d] is %d, not %d\n", l.w, l.h, l.c, l.k, l.kw, l.kh, l.sx, l.sy, l.left, l.right, l.top,
                                l.bottom, l.clip, l.bias_shift, l.shift, l.relu, l.line_gap,
                                l.surface_gap, l.image, l.depthwise, l.max, l.wide, k, oy, ox, got, (int)v);
                    std::exit(1);
                }
            }
    // Nothing else may be written: atoms after the last, and channels after the last kernel's.
    for (int i = 0; i < (int)sizeof out; i++) {
        const int k = i < l.first_out ? l.kernels() : (i - l.first_out) / 8 / (ow * l.out_lines()) * 8 + i % 8;
        if (k >= l.kernels() && out[i] != 99) std::printf("FAIL: wrote out[%d]\n", i), std::exit(1);
    }
    if (overhead < 0) overhead = cycles - l.steps() - l.wide - l.two;
    if (cycles - l.steps() - l.wide - l.two != overhead) std::printf("FAIL: %ld cycles for %ld steps\n", cycles, l.steps()), std::exit(1);
    cases++, slide_cases += l.slide, two_cases += l.two, wide_cases += l.wide && l.depthwise && !l.slide, wide8_cases += l.wide && !l.depthwise, total_steps += l.steps(), total_cycles += cycles, total_macs += (long)l.k * ow * oh * l.kw * l.kh * (l.depthwise ? 1 : l.c);
}

int main(int argc, char **argv) {
    const int count = argc > 1 ? std::atoi(argv[1]) : 1000;
    // width height channels kernels kw kh sx sy left right top bottom pad clip bias_shift shift relu (gaps)
    check({1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, false}, 8);
    check({8, 8, 8, 8, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 4, false}, 8);        // pointwise
    check({8, 8, 16, 16, 3, 3, 1, 1, 1, 1, 1, 1, 0, 0, 0, 8, true}, 16);      // "same" padding, whole groups
    check({9, 7, 13, 11, 3, 3, 2, 2, 1, 1, 1, 1, -5, 2, 3, 9, false}, 128);   // nothing a multiple of 8, stride 2
    check({5, 5, 3, 9, 5, 5, 1, 1, 0, 0, 0, 0, 0, 0, 0, 6, false}, 32);       // one output for each kernel
    Layer largest{4, 4, 64, 8, 4, 4, 4, 4, 0, 0, 0, 0, 0, 0, 0, 14, false};
    largest.wide = KERNELS == 4; // without, its weights are too many: half of a row is not used
    check(largest, 128);                                                       // the largest sum
    // The memories filled to their last elements: nothing may be read behind them.
    check({8, 8, 64, 64, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 12, false}, 128);   // feature, operand and out
    Layer full{3, 3, 64, 32, 2, 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 12, false};
    full.wide = KERNELS == 4; // without, half of a row is not used
    check(full, 128);                                                          // weight
    while (cases < count) {
        const int small = pick(0, 1);
        const bool image = pick(0, 3) == 0;
        Layer l{pick(1, 12), pick(1, 12), pick(1, image ? 4 : small ? 8 : 40), pick(1, small ? 8 : 24), pick(1, 5), pick(1, 5), pick(1, 3), pick(1, 3)};
        const bool three = KERNELS == 4 && !image && pick(0, 3) == 0;
        if (three) l.kw = l.kh = 3;
        l.left = pick(0, l.kw - 1), l.right = pick(0, l.kw - 1), l.top = pick(0, l.kh - 1), l.bottom = pick(0, l.kh - 1);
        l.pad = pick(0, 1) ? 0 : pick(-128, 127);
        l.clip = pick(0, 1) ? 0 : pick(0, 20), l.bias_shift = pick(0, 1) ? 0 : pick(0, 2) ? pick(0, 16) : 16;
        l.shift = pick(0, 2) ? pick(0, 12) : pick(0, 31), l.relu = pick(0, 3) == 0;
        l.line_gap = pick(0, 2) ? 0 : pick(0, 5), l.surface_gap = pick(0, 2) ? 0 : pick(0, 9);
        l.weight_row = pick(0, 2) ? 0 : pick(1, 500), l.image = image;
        if (!image && pick(0, 3) == 0) l.depthwise = true, l.k = l.c, l.max = pick(0, 1), l.wide = true;
        l.wide = KERNELS == 4 && l.atoms() * l.columns() * l.kh > 1 && (l.wide ? pick(0, 3) : pick(0, 1));
        if (three && pick(0, 1)) l.depthwise = l.wide = l.slide = true, l.max = false, l.k = l.c;
        if (l.slide && pick(0, 1)) l.sy = 1, l.two = true;
        l.first_kernel = pick(0, 2) ? 0 : pick(1, 5) * 8, l.first_out = pick(0, 2) ? 0 : pick(1, 256) * 8, l.first_atom = pick(0, 2) ? 0 : pick(1, 511);
        if (l.fits()) check(l, pick(0, 3) ? 4 << pick(0, 4) : 128);
    }
    for (long n : {seen_high, seen_low, seen_tie, seen_negative_tie, seen_wide_high, seen_wide_low, seen_relu})
        if (n < 100) std::puts("FAIL: a case of the arithmetic that hardly came up"), std::exit(1);
    if (KERNELS == 4 && (wide_cases < 100 || wide8_cases < 100 || slide_cases < 100 || two_cases < 100)) std::puts("FAIL: too few layers with 8 kernels a step"), std::exit(1);
    std::printf("ok: %ld layers, %ld MACs in %ld cycles, %.2f a cycle (%d at most; %ld cycles more than steps in each)\n", cases,
                total_macs, total_cycles, (double)total_macs / total_cycles, KERNELS == 4 ? 64 : 8 * KERNELS, overhead);
}
