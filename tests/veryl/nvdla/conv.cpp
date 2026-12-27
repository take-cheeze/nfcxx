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
// With 4, `wide` is for 8 kernels a step: these have sums of their own, and go through the rest behind the first four.
#if KERNELS == 4
#define EACH_MORE(X) X(4, 0) X(5, 1) X(6, 2) X(7, 3)
#define ROW 64 // bytes of the weights: of 8 kernels
#else
#define EACH_MORE(X)
#define ROW (8 * KERNELS)
#endif

// V shifted by a variable N, from 0 to 31: the generator takes only shifts by constants.
#define SHIFT(TO, OP, N) \
    TO = (N) & 16 ? TO OP 16 : TO; \
    TO = (N) & 8 ? TO OP 8 : TO; \
    TO = (N) & 4 ? TO OP 4 : TO; \
    TO = (N) & 2 ? TO OP 2 : TO; \
    TO = (N) & 1 ? TO OP 1 : TO;

// feature: FEATURES bytes, a power of 2, and a place behind its end is one at its start (a ring).
// feature: `atoms` surfaces, `surface` atoms apart, of h lines, `line` atoms apart, of w atoms of 8 channels. weight: by groups
// of 8 kernels (the last may be smaller); in a group, atoms -> kh -> kw -> the group's kernels -> 8 channels. operand: bias and
// multiplier of each kernel. out: atoms of 8 kernels, ow in a line, oh lines, out_surface = ow * oh. `atoms` is the
// channels / 8 and `kernels` a multiple of KERNELS: smaller inputs are filled up with zero weights. pad is the value around the
// input. y = sat8(round(sat32(round(sum / 2**clip) + bias * 2**bias_shift) * multiplier / 2**shift)), rounding halves away from 0;
// With depthwise each group of 8 kernels has the next surface as its input, for depthwise convolutions and pooling, and atoms is 1. With
// max the products' maximum takes the place of their sum: with one weight of 1 a step, of the input.
// step_row is line * sy, and corner -(top * line) - left: multiplied here, a loop counter reached that multiplier through logic, and the row's
// address behind it was the longest path.
// The weights begin at row weight_row, of ROW bytes each: 8 for each of KERNELS kernels, and with 4 as many again, used with wide only. clip is up to 30, shift up to 31, bias_shift up to 16. |sum| has to be
// below 2**30, as it is with less than 2**16 weights a kernel.
// With wide (KERNELS 4, kernels a multiple of 8, atoms * kw * kh at least 2) a step is for all 8 kernels of a group, and a row has the 8
// channels of each. With depthwise kernel N has its own channel of the step's atom, times the first of its 8 bytes; the two behind it are
// for that channel 3 and 6 steps before, and the others are not used: all of these are 0 but for slide.
// With slide (wide and depthwise, a kernel of 3x3) a step is for a row of the kernel: its last column is read, and the two before it
// are what was read 3 and 6 steps before, in the same line. So kw is 1, sx is 1 and ow counts the columns of the input from the first kernel's
// last one on, with those between two kernels: (outputs of a line - 1) * slide + 3 with the two in front, slide being the stride. The sum of
// a column where no kernel ends is stored where the next one's goes.
// With `second` too (slide with a stride of 1 along the height) it is two lines of the output at a time, from 4 rows of the input: kh is 4, oh counts
// such pairs, step_row is line * 2, sy is 2 and second = ow * 8 + 8 of the output's line, in bytes. Each kernel then has two sums: the first three of its 8 bytes are for the
// upper line, whose fourth row is of 0, and those from the fifth on for the lower line, whose first row is of 0. The columns before are 4 and 8 steps back.
// The kernels' operands begin at first_kernel, the output at out[first_out], both multiples of 8. corner may have a place in feature added.
#ifndef FEATURES
#define FEATURES 4096
#endif
extern "C" void conv(const int8_t feature[], const int8_t weight[], const int16_t operand[], int8_t out[], int16_t w, int16_t h,
                     int16_t line, int16_t surface, int16_t atoms, int16_t kernels, int16_t kw, int16_t kh, int16_t sx, int16_t sy,
                     int16_t left, int16_t top, int16_t ow, int16_t oh, int16_t out_surface, int8_t pad, uint8_t clip,
                     uint8_t bias_shift, uint8_t shift, bool relu, int16_t weight_row, bool depthwise, bool max,
                     int16_t step_row, int16_t corner, int16_t first_kernel, int16_t first_out, bool wide, uint8_t slide, int16_t second) {
    const bool eight = KERNELS == 4 && wide;
    const int16_t at_once = eight ? 8 : KERNELS;
    // What to add before a shift right by clip that rounds halves away from 0: to a sum below 0 one less.
    int32_t half = kernels > 0; // 1; written so, the compiler makes a shift by a variable of these, which the generator does not take
    SHIFT(half, <<, clip)
    half = half >> 1;
    const int32_t half_below = clip != 0 ? half - 1 : 0;
    int16_t origin = corner; // the first atom of the group's input
    int16_t s = kw, r = kh, a = atoms, x = ow, y = oh, k = first_kernel; // counters, but for k down to 1
    int16_t col = -left, row = -top, col0 = -left, row0 = -top; // in the input, of this step and of the kernel's corner
    int16_t at = corner, at_line = corner, at_atom = corner, at_x = corner, at_y = corner; // atoms: this one, where its loops began
    int16_t step = eight ? 1 : (kernels < 8 ? kernels : 8) >> LOG_KERNELS;
    int16_t wt = weight_row, wt_k = weight_row, wt_group = weight_row; // rows of the weights: this one, this kernel's first, the group's
    int16_t to = first_out, to_surface = first_out, rest = kernels - at_once; // the kernels after these
    bool first = true, done = false;
    int16_t skip = slide != 0 ? 2 : 0; // with slide: columns before the next one that a kernel ends in
#if KERNELS == 4
    // The atoms of the last 8 steps.
#define HELD(L) int8_t held1##L = 0, held2##L = 0, held3##L = 0, held4##L = 0, held5##L = 0, held6##L = 0, held7##L = 0, held8##L = 0;
    HELD(0) HELD(1) HELD(2) HELD(3) HELD(4) HELD(5) HELD(6) HELD(7)
    const bool own = wide && depthwise; // each kernel has its channel
#define IN0(N) (own ? d##N : d0)
#define IN1(N) (own ? back1##N : d1)
#define IN2(N) (own ? back2##N : d2)
#define IN4(N) (own ? d##N : d4)
#define IN5(N) (own ? back1##N : d5)
#define IN6(N) (own ? back2##N : d6)
    const bool two = second != 0;
    const int16_t to_lower = second - 12; // from the upper line's last 4 kernels to the lower line's first
    bool lower1 = false, lower2 = false; // what is stored with the step is of the lower line
    bool first_lower1 = false;           // the step is the first of the lower line's sums
#else
#define IN0(N) d0
#define IN1(N) d1
#define IN2(N) d2
#endif
#if KERNELS != 4
#define IN4(N) d4
#define IN5(N) d5
#define IN6(N) d6
#endif
#define IN3(N) d3
#define IN7(N) d7
    // What one step leaves for the next one to go on with is in a register, so these cut the arithmetic into shorter paths. The
    // number is how many steps ago the step began that a value belongs to; `done6` ends the loop when the last one is through.
    // Nothing long is behind a multiplier: nextpnr knows no times for one that uses its register, and so does not look at what follows.
    bool first0 = false, done0 = false, first1 = false, done1 = false, done2 = false, done3 = false, done4 = false, done5 = false, done6 = false;
    int16_t k0 = 0, r0 = 0, to0 = first_out, k1 = 0, k2 = 0, to1 = first_out, to2 = first_out, to3 = first_out, to4 = first_out, to5 = first_out, to6 = first_out; // written from the start on
#define STATE(N) \
    int32_t pair0##N = 0, pair1##N = 0, pair2##N = 0, pair3##N = 0, sum##N = 0, acc##N = 0, clipped##N = 0, bias##N = 0, magnitude##N = 0; \
    uint32_t factor##N = 0; /* a magnitude, and the next */ \
    uint16_t scale4##N = 0; \
    uint64_t scaled##N = 0; \
    int16_t scale##N = 0; \
    bool minus##N = false, minus4##N = false, minus5##N = false;
    EACH(STATE)
#define STATE_MORE(M, N) int32_t pair0##M = 0, pair1##M = 0, pair2##M = 0, pair3##M = 0, sum##M = 0, acc##M = 0, late##N = 0, low_sum##N = 0, low_sum##M = 0, low_acc##N = 0, low_acc##M = 0;
    EACH_MORE(STATE_MORE)
    bool high1 = false, high2 = false; // the step is the first of a sum, and what is stored with it are the last 4 kernels' outputs of the sum before
    (void)high2;
    int32_t half1 = 0, half_below1 = 0; // the two above in registers, else their shift is in one path with the sum's; first used by the third step
    while (!done6) {
        // From the last to the first, since each reads what the one before it left in the step before.
        const int32_t store_at = to6, param = k2 * 2;
#define STORE(N) \
        const int32_t rounded##N = (magnitude##N + 1) >> 1; /* at most 256 */ \
        const int32_t y##N = minus##N ? (relu ? 0 : rounded##N > 128 ? -128 : -rounded##N) : rounded##N > 127 ? 127 : rounded##N; \
        out[store_at + N] = (int8_t)y##N;
        EACH(STORE)
#define NARROW(FROM, TO, BY, BITS, N) /* one stage of a shift right of which 9 bits are wanted, or that there are more */ \
        const uint32_t TO##N = (shift & BY ? FROM##N >> BY : FROM##N) & ((1 << BITS) - 1); \
        const bool TO##more##N = ((shift & BY ? FROM##N >> BY : FROM##N) >> BITS) != 0;
#define SCALE(N) /* twice the product's magnitude, shifted; from 511 on it is all the same */ \
        const uint64_t m##N = scaled##N << 1; \
        minus##N = minus5##N; \
        const uint64_t m16##N = shift & 16 ? m##N >> 16 : m##N; \
        const uint32_t ma##N = (uint32_t)m16##N & 0xffffff; \
        NARROW(ma, mb, 8, 16, N) NARROW(mb, mc, 4, 12, N) NARROW(mc, md, 2, 10, N) NARROW(md, me, 1, 9, N) \
        const bool more##N = (m16##N >> 24) != 0 || mbmore##N || mcmore##N || mdmore##N || memore##N; \
        magnitude##N = more##N ? 511 : (int32_t)me##N;
        EACH(SCALE)
#define HALVES(N) /* the product in halves, each for one multiplier of the chip, whose output register is in it */ \
        const uint32_t upper_part##N = (uint32_t)(uint16_t)(factor##N >> 16) * scale4##N, lower_part##N = (uint32_t)(uint16_t)factor##N * scale4##N; \
        scaled##N = (((uint64_t)upper_part##N << 16) + lower_part##N) & 0x7fffffffffff; /* it is below 2**47 */ \
        minus5##N = minus4##N;
        EACH(HALVES)
#define BIAS(N) \
        const int32_t biased##N = (int32_t)((uint32_t)clipped##N + (uint32_t)bias##N); \
        const bool wide##N = ((clipped##N ^ biased##N) & (bias##N ^ biased##N)) < 0; /* the sum has the sign of neither */ \
        const bool below##N = wide##N ? bias##N < 0 : biased##N < 0; \
        const uint32_t positive##N = biased##N < 0 ? 0u - (uint32_t)biased##N : (uint32_t)biased##N; \
        factor##N = !wide##N ? positive##N : bias##N < 0 ? 0x80000000u : 0x7fffffffu; \
        scale4##N = (uint16_t)(scale##N < 0 ? -scale##N : scale##N); \
        minus4##N = below##N != (scale##N < 0);
        EACH(BIAS)
#if KERNELS == 4
#define TAKE(N) (high2 ? late##N : lower2 ? low_acc##N : acc##N)
#else
#define TAKE(N) acc##N
#endif
#define CLIP(N) \
        const int32_t whole##N = TAKE(N), round##N = whole##N < 0 ? half_below1 : half1; \
        int32_t c##N = whole##N + round##N; \
        SHIFT(c##N, >>, clip) \
        clipped##N = c##N; \
        int32_t b##N = operand[param + N * 2]; \
        SHIFT(b##N, <<, bias_shift) \
        bias##N = b##N; \
        scale##N = operand[param + N * 2 + 1];
        EACH(CLIP)
        half1 = half, half_below1 = half_below;
#define ACCUMULATE(N) /* a maximum is of one product a step, which 16 bits hold */ \
        const bool keep##N = max && !first1 && (int16_t)acc##N >= (int16_t)sum##N; \
        const int32_t before##N = first1 || max ? 0 : acc##N; \
        acc##N = keep##N ? acc##N : before##N + sum##N;
#define LATE(M, N) late##N = lower1 ? low_acc##M : acc##M;
        EACH_MORE(LATE)
        EACH(ACCUMULATE)
#define ACCUMULATE_MORE(M, N) ACCUMULATE(M)
        EACH_MORE(ACCUMULATE_MORE)
#if KERNELS == 4
        // At most 9 products: 19 bits. It stays in a column's first step, which is no step of it: there may be none after the last column.
#define LOWER(N) low_acc##N = first1 ? low_acc##N : (int32_t)((uint32_t)((first_lower1 ? 0 : low_acc##N) + low_sum##N) << 13) >> 13;
#define LOWER_MORE(M, N) LOWER(N) LOWER(M)
        EACH_MORE(LOWER_MORE)
        // The upper line's sums are there after a column's third step and stored with that and the fourth, the lower line's with the next two.
        const bool lower = two && r0 >= 3, high = two ? r0 == 1 || r0 == 3 : eight && first0, through = !high && !lower;
        first_lower1 = r0 == 3;
        lower2 = lower1, lower1 = lower;
        to6 = to5, to5 = to4, to4 = to3, to3 = to2, to2 = to1, to1 = high ? to1 + 4 : lower ? to1 + to_lower : to0 + (k0 & 7);
        k2 = k1, k1 = high ? k1 + 4 : lower ? k1 & ~4 : k0;
#else
        const bool high = false, through = true;
        to6 = to5, to5 = to4, to4 = to3, to3 = to2, to2 = to1, to1 = to0 + (k0 & 7);
        k2 = k1, k1 = k0;
#endif
        high2 = high1, high1 = high;
        done6 = done5, done5 = done4, done4 = done3, done3 = done2, done2 = done1, done1 = done0 && through;
        first1 = first0;
        first0 = first, done0 = done, r0 = r, k0 = k, to0 = to;
        (void)r0;

#if KERNELS == 4
#define UPPER(N, V) low_sum##N = (V); const int32_t upper##N = two ? 0 : (V);
#else
#define UPPER(N, V) const int32_t upper##N = (V);
#endif
#define SUM(N) \
        UPPER(N, pair2##N + pair3##N) \
        sum##N = (pair0##N + pair1##N) + upper##N;
        EACH(SUM)
#define SUM_MORE(M, N) SUM(M)
        EACH_MORE(SUM_MORE)

        const bool inside = (uint16_t)col < (uint16_t)w && (uint16_t)row < (uint16_t)h && !done;
#if KERNELS == 4
#define BACK(L) const int8_t back1##L = two ? held4##L : held3##L, back2##L = two ? held8##L : held6##L;
        BACK(0) BACK(1) BACK(2) BACK(3) BACK(4) BACK(5) BACK(6) BACK(7)
#endif
        const int32_t from = (inside ? at : 0) & (FEATURES / 8 - 1), wt_row = done ? 0 : wt; // the memory is a ring
#define INPUT(L) const int8_t v##L = feature[from * 8 + L], d##L = inside ? v##L : pad;
        INPUT(0) INPUT(1) INPUT(2) INPUT(3) INPUT(4) INPUT(5) INPUT(6) INPUT(7)
#define PRODUCT(N, L) p##N##L
#define MULTIPLY(N, L) \
        const int8_t w##N##L = weight[wt_row * ROW + N * 8 + L]; \
        const int32_t p##N##L = IN##L(N) * w##N##L;
#define PRODUCTS(N) MULTIPLY(N, 0) MULTIPLY(N, 1) MULTIPLY(N, 2) MULTIPLY(N, 3) MULTIPLY(N, 4) MULTIPLY(N, 5) MULTIPLY(N, 6) MULTIPLY(N, 7)
#define PAIR(N, K, L) ((int32_t)((uint32_t)(PRODUCT(N, K) + PRODUCT(N, L)) << 15) >> 15) /* 17 bits: no logic for the others */
#define PAIRS(N) \
        PRODUCTS(N) \
        pair0##N = PAIR(N, 0, 1), pair1##N = PAIR(N, 2, 3), pair2##N = PAIR(N, 4, 5), pair3##N = PAIR(N, 6, 7);
        EACH(PAIRS)
#define PAIRS_MORE(M, N) PAIRS(M)
        EACH_MORE(PAIRS_MORE)
#if KERNELS == 4
#define HOLD(L) held8##L = held7##L, held7##L = held6##L, held6##L = held5##L, held5##L = held4##L, held4##L = held3##L, held3##L = held2##L, held2##L = held1##L, held1##L = d##L;
        HOLD(0) HOLD(1) HOLD(2) HOLD(3) HOLD(4) HOLD(5) HOLD(6) HOLD(7)
#endif

        const bool end_s = s == 1, end_r = end_s && r == 1, end_a = end_r && a == 1, end_x = end_a && x == 1, end_y = end_x && y == 1;
        const int16_t next_k = k + at_once, next_rest = rest - at_once;
        const bool end_group = end_y && (next_k & 7) == 0;
        const int16_t next_line = at_line + line, next_atom = at_atom + surface, next_x = at_x + sx, next_y = at_y + step_row;
        const int16_t next_origin = origin + surface;
        origin = end_group && depthwise ? next_origin : origin;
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
        const int16_t next_to = to + (end_x && second != 0 ? second : 8), next_surface = to_surface + out_surface * 8;
        to_surface = end_group ? next_surface : to_surface;
        to = end_y ? to_surface : end_a && skip == 0 ? next_to : to;
        skip = slide == 0 ? 0 : end_x ? 2 : !end_a ? skip : skip == 0 ? slide - 1 : skip - 1;
        s = end_s ? kw : s - 1;
        r = end_r ? kh : end_s ? r - 1 : r;
        a = end_a ? atoms : end_r ? a - 1 : a;
        x = end_x ? ow : end_a ? x - 1 : x;
        y = end_y ? oh : end_x ? y - 1 : y;
        first = end_a;
        done = done || (end_y && rest <= 0);
        const bool go_on = end_y && rest > 0;
        rest = end_y ? next_rest : rest;
        k = go_on ? next_k : k; // after the last it stays, as operand is still read there
    }
}
