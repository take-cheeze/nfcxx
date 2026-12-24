// A direct convolution of int8 data with the post-processing behind it, on the memory layouts of NVDLA's nv_small
// (docs/notes/veryl-nvdla.md): 8 input channels and KERNELS kernels a cycle. Sizes are arguments. The loop nest over kernels,
// rows, columns, atoms, kernel rows and kernel columns is written as one loop, so that scripts/pathb-veryl-emit.rb makes one
// pipeline of it: `end_*` say which counters are at their last value, and an output is stored in every step of its sum, the
// last time with all of it. The helpers are macros since the generator takes no calls.
#include <stdint.h>
#ifndef KERNELS
#define KERNELS 1
#endif
#if KERNELS == 1
#define LOG_KERNELS 0
#define EACH(X) X(0)
#elif KERNELS == 2
#define LOG_KERNELS 1
#define EACH(X) X(0) X(1)
#else // 4
#define LOG_KERNELS 2
#define EACH(X) X(0) X(1) X(2) X(3)
#endif

// V shifted by a variable N, from 0 to 31: the generator takes only shifts by constants.
#define SHIFT(TO, OP, N) \
    TO = (N) & 16 ? TO OP 16 : TO; \
    TO = (N) & 8 ? TO OP 8 : TO; \
    TO = (N) & 4 ? TO OP 4 : TO; \
    TO = (N) & 2 ? TO OP 2 : TO; \
    TO = (N) & 1 ? TO OP 1 : TO;

// feature: `atoms` surfaces, `surface` atoms apart, of h lines, `line` atoms apart, of w atoms of 8 channels. weight: by groups
// of 8 kernels (the last may be smaller); in a group, atoms -> kh -> kw -> the group's kernels -> 8 channels. operand: bias and
// multiplier of each kernel. out: atoms of 8 kernels, ow in a line, oh lines, out_surface = ow * oh. `atoms` is the
// channels / 8 and `kernels` a multiple of KERNELS: smaller inputs are filled up with zero weights. pad is the value around the
// input. y = sat8(round(sat32(round(sum / 2**clip) + bias * 2**bias_shift) * multiplier / 2**shift)), rounding halves away from 0;
// The weights begin at row weight_row, of 8 * KERNELS bytes each. clip and shift are up to 31, bias_shift up to 16. |sum| has to be below 2**31, as it is with less than 2**17 weights a kernel.
extern "C" void conv(const int8_t feature[], const int8_t weight[], const int16_t operand[], int8_t out[], int16_t w, int16_t h,
                     int16_t line, int16_t surface, int16_t atoms, int16_t kernels, int16_t kw, int16_t kh, int16_t sx, int16_t sy,
                     int16_t left, int16_t top, int16_t ow, int16_t oh, int16_t out_surface, int8_t pad, uint8_t clip,
                     uint8_t bias_shift, uint8_t shift, bool relu, int16_t weight_row) {
    const int16_t step_row = line * sy, origin = -(top * line) - left;
    int16_t s = kw, r = kh, a = atoms, x = ow, y = oh, k = 0;   // counters, but for k down to 1
    int16_t col = -left, row = -top, col0 = -left, row0 = -top; // in the input, of this step and of the kernel's corner
    int16_t at = origin, at_line = origin, at_atom = origin, at_x = origin, at_y = origin; // atoms: this one, where its loops began
    int16_t step = (kernels < 8 ? kernels : 8) >> LOG_KERNELS;
    int16_t wt = weight_row, wt_k = weight_row, wt_group = weight_row; // rows of the weights: this one, this kernel's first, the group's
    int16_t to = 0, to_surface = 0;
    bool first = true, done = false;
    // What one step leaves for the next one to go on with is in a register, so these cut the arithmetic into shorter paths. The
    // number is how many steps ago the step began that a value belongs to; `done5` ends the loop when the last one is through.
    bool first1 = false, done1 = false, done2 = false, done3 = false, done4 = false, done5 = false;
    int16_t k1 = 0, k2 = 0, to1 = 0, to2 = 0, to3 = 0, to4 = 0, to5 = 0;
#define STATE(N) \
    int32_t sum##N = 0, acc##N = 0, clipped##N = 0, bias##N = 0, factor##N = 0, magnitude##N = 0; \
    int16_t scale##N = 0, scale4##N = 0; \
    bool minus##N = false;
    EACH(STATE)
    while (!done5) {
        // From the last to the first, since each reads what the one before it left in the step before.
        const int32_t store_at = to5, param = k2 * 2;
#define STORE(N) \
        const int32_t rounded##N = (magnitude##N + 1) >> 1; /* at most 256 */ \
        const int32_t y##N = minus##N ? (relu ? 0 : rounded##N > 128 ? -128 : -rounded##N) : rounded##N > 127 ? 127 : rounded##N; \
        out[store_at + N] = (int8_t)y##N;
        EACH(STORE)
#define SCALE(N) /* twice the product's magnitude, shifted; from 511 on it is all the same */ \
        const int64_t scaled##N = (int64_t)factor##N * scale4##N; \
        minus##N = scaled##N < 0; \
        uint64_t m##N = (uint64_t)(minus##N ? -scaled##N : scaled##N) << 1; \
        SHIFT(m##N, >>, shift) \
        magnitude##N = (m##N >> 9) != 0 ? 511 : (int32_t)m##N;
        EACH(SCALE)
#define BIAS(N) \
        const int64_t biased##N = (int64_t)clipped##N + bias##N; \
        factor##N = biased##N > (int64_t)INT32_MAX ? INT32_MAX : biased##N < (int64_t)INT32_MIN ? INT32_MIN : (int32_t)biased##N; \
        scale4##N = scale##N;
        EACH(BIAS)
#define CLIP(N) \
        uint32_t c##N = (uint32_t)(acc##N < 0 ? -acc##N : acc##N) << 1; \
        SHIFT(c##N, >>, clip) \
        const int32_t half##N = (int32_t)((c##N >> 1) + (c##N & 1)); \
        clipped##N = acc##N < 0 ? -half##N : half##N; \
        int32_t b##N = operand[param + N * 2]; \
        SHIFT(b##N, <<, bias_shift) \
        bias##N = b##N; \
        scale##N = operand[param + N * 2 + 1];
        EACH(CLIP)
#define ACCUMULATE(N) acc##N = (first1 ? 0 : acc##N) + sum##N;
        EACH(ACCUMULATE)
        to5 = to4, to4 = to3, to3 = to2, to2 = to1, to1 = to + (k & 7);
        k2 = k1, k1 = k;
        done5 = done4, done4 = done3, done3 = done2, done2 = done1, done1 = done;
        first1 = first;

        const bool inside = (uint16_t)col < (uint16_t)w && (uint16_t)row < (uint16_t)h && !done;
        const int32_t from = inside ? at : 0, wt_row = done ? 0 : wt;
#define INPUT(L) const int8_t v##L = feature[from * 8 + L], d##L = inside ? v##L : pad;
        INPUT(0) INPUT(1) INPUT(2) INPUT(3) INPUT(4) INPUT(5) INPUT(6) INPUT(7)
#define PRODUCT(N, L) d##L * weight[wt_row * (8 * KERNELS) + N * 8 + L]
#define SUM(N) \
        sum##N = ((PRODUCT(N, 0) + PRODUCT(N, 1)) + (PRODUCT(N, 2) + PRODUCT(N, 3))) + \
                 ((PRODUCT(N, 4) + PRODUCT(N, 5)) + (PRODUCT(N, 6) + PRODUCT(N, 7)));
        EACH(SUM)

        const bool end_s = s == 1, end_r = end_s && r == 1, end_a = end_r && a == 1, end_x = end_a && x == 1, end_y = end_x && y == 1;
        const int16_t next_k = k + KERNELS, rest = kernels - next_k;
        const bool end_group = end_y && (next_k & 7) == 0;
        const int16_t next_line = at_line + line, next_atom = at_atom + surface, next_x = at_x + sx, next_y = at_y + step_row;
        at = !end_s ? at + 1 : !end_r ? next_line : !end_a ? next_atom : !end_x ? next_x : !end_y ? next_y : origin;
        at_line = !end_s ? at_line : at;
        at_atom = !end_r ? at_atom : at;
        at_x = !end_a ? at_x : at;
        at_y = !end_x ? at_y : at;
        const int16_t next_col0 = col0 + sx, next_row0 = row0 + sy;
        col0 = !end_a ? col0 : !end_x ? next_col0 : -left;
        row0 = !end_x ? row0 : !end_y ? next_row0 : -top;
        col = !end_s ? col + 1 : col0;
        row = !end_s ? row : !end_r ? row + 1 : row0;
        // The last row of a group is the one before the next group's first.
        const int16_t next_wt = wt + step, after_wt = wt + 1, after_k = wt_k + 1;
        wt_group = end_group ? after_wt : wt_group;
        wt_k = end_group ? after_wt : end_y ? after_k : wt_k;
        wt = end_a ? wt_k : next_wt;
        step = end_group && rest < 8 ? rest >> LOG_KERNELS : step;
        const int16_t next_to = to + 8, next_surface = to_surface + out_surface * 8;
        to_surface = end_group ? next_surface : to_surface;
        to = end_y ? to_surface : end_a ? next_to : to;
        s = end_s ? kw : s - 1;
        r = end_r ? kh : end_s ? r - 1 : r;
        a = end_a ? atoms : end_r ? a - 1 : a;
        x = end_x ? ow : end_a ? x - 1 : x;
        y = end_y ? oh : end_x ? y - 1 : y;
        first = end_a;
        done = done || (end_y && rest <= 0);
        k = end_y && rest > 0 ? next_k : k; // after the last it stays, as operand is still read there
    }
}
