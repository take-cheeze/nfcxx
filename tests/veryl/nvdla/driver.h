// A layer of any size on conv.cpp's module in a LiteX SoC (scripts/veryl_litex.py, with strided copies of `feature` and `out` and a
// window for `feature`): what its memories cannot hold at once is split, by kernels and then by lines of the output. All arrays are in
// the SDRAM.
#pragma once
#include <stdint.h>

#ifndef RELAYS
#define RELAYS 1 // 0: no layer in the way of Relay
#endif
#define ROW (KERNELS == 4 ? 64 : 8 * KERNELS) // bytes of a row of the weights' memory

struct Layer {
    int w, h, c, k, kw, kh, sx, sy, left, right, top, bottom, pad, clip, bias_shift, shift;
    bool relu;
    // The input is an image: [h][w][c] bytes without gaps, c up to 4. The copier makes an atom of each pixel of a line with its padding,
    // which ends with that pixel and has the ones before it in front, so that a step takes pixels() of a kernel's row.
    bool image;
    // Each kernel has a channel of its own as its input (c == k; its other weights are 0). With max too, the maximum of the products takes the
    // place of their sum. So weights of 1 make a pooling: of the maximum, or of the average with a multiplier and shift for 1 / (kw * kh).
    bool depthwise, max;
    // The sum of two tensors of the same shape, each times a weight: a depthwise kernel of two rows, the first in one of them and the second
    // in the other. depthwise is set, c == k and all of the kernel's size and stride 1. A kernel's weights are two atoms.
    bool sum;
    // All kernels have the same weights, as a pooling has (depthwise, of 1): a part's are those of the first, which alone are loaded.
    bool pool;
    // With KERNELS 4: the weights are of 4 bits in the SDRAM, two in a byte with the first in its low half, and the copier makes bytes of them.
    bool small;
    // conv.cpp's `second`, for slide() with a stride of 1 along the height: two lines of the output at a time, of 4 steps a column and not 6. The weights are
    // there twice, so they are 4 rows: a row's three for the upper line, and in the other half of the slot those of the row before, for the lower line.
    bool two;
    int packed(int bytes) const { return small ? bytes / 2 : bytes; } // of the weights' in the module's memory, those in the SDRAM
    bool shared() const { return pool && depthwise && k % 8 == 0; }
    int ow() const { return (left + w + right - kw) / sx + 1; }
    int oh() const { return (top + h + bottom - kh) / sy + 1; }
    int pixels() const { return image ? 8 / c : 1; }
    int atoms() const { return image ? (kw + pixels() - 1) / pixels() : depthwise ? 1 : surfaces(); } // that a step's kernel row or column needs
    int surfaces() const { return (c + 7) / 8; }
    // conv.cpp's: a step for each row of a depthwise kernel of 3x3, and a sum for each column of the input from the kernel's last one on.
    bool slide() const { return KERNELS == 4 && depthwise && !max && !sum && kw == 3 && kh == 3; }
    int sums() const { return slide() ? (ow() - 1) * sx + 3 : ow(); }                 // of a line of the output
    int columns() const { return image || slide() ? 1 : kw; }                         // steps along a kernel's row, for each of them
    int rows() const { return sum ? 2 : kh; }
    int line() const { return image ? left + w + right : w; }                         // atoms
    int line_bytes(int k) const { return line() * (image ? 1 : depthwise ? k / 8 : surfaces()) * 8; } // in the module's memory, for k kernels
    int step_rows() const { return two ? 4 : rows(); }
    int taps() const { return columns() * step_rows() * atoms(); } // steps of a sum, or with two of two
    int turns(int lines) const { return two ? (lines + 1) / 2 : lines; } // of the module's loop over the lines of the output
    int written(int lines) const { return two ? turns(lines) * 2 : lines; } // one more than an odd number, behind them
    // With KERNELS 4 the module takes 8 kernels a step where a sum has at least the 2 steps it needs to put them out. A row of
    // the weights then has 8 channels of each of the 8, or with depthwise, where a kernel has one product a step, its weight and 7 of 0
    // (with slide the row's three, the last column first, and 5). Without wide a row's second half is not used.
    bool wide() const { return KERNELS == 4 && taps() > 1; }
    int at_once() const { return wide() ? 8 : KERNELS; }
    int kernels() const { return (k + at_once() - 1) / at_once() * at_once(); }
    int kernel_bytes() const { return taps() * (ROW / at_once()); }
    int in_group(int group) const { return kernels() - group < 8 ? kernels() - group : 8; }
    // Of 8 bytes, for each step of a group's kernels, and which kernel has slot n of them (the layer's kernels and slots counted): -1 for none.
    int slots(int group) const { return KERNELS == 4 ? (wide() ? 8 : in_group(group) * 2) : in_group(group); }
    int kernel_of(int group, int n) const { return KERNELS != 4 || wide() ? n : (n - group) % 8 < 4 ? group + (n - group) / 8 * 4 + (n - group) % 8 : -1; }
    int slot_of(int k) const { return KERNELS != 4 || wide() ? k % 8 : k % 8 / 4 * 8 + k % 4; } // in its group
    bool weights_fit() const { return kernels() * kernel_bytes() <= WEIGHTS; } // all at once
    int in_bytes() const { return image ? w * h * c : w * h * surfaces() * 8; }
    int out_bytes() const { return ow() * oh() * ((k + 7) / 8) * 8; }
    long macs() const { return (long)k * ow() * oh() * kw * rows() * (depthwise ? 1 : c); }
    // Which weight is at byte `b` of slot `slot` of the group at kernel `group`, of its atom `a` in column `s` (but for two): false for none, which has to be 0.
    bool weight_at(int group, int slot, int a, int s, int b, int &column, int &channel) const {
        if (wide() && depthwise) return column = slide() ? 2 - b : s, channel = slot, slot < k && b < (slide() ? 3 : 1);
        const int n = kernel_of(group, slot);
        if (n < 0 || n >= k) return false;
        if (depthwise) return column = s, channel = n, b == n % 8;
        column = image ? kw - 1 - a * pixels() - (7 - b) / c : s;
        channel = image ? c - 1 - (7 - b) % c : a * 8 + b;
        return image ? column >= 0 && (7 - b) / c < pixels() : channel < c;
    }
};

// A layer of 1x1 whose weights do not fit in the module at once and whose input does not either: groups of 8 kernels relieve one another. The
// weights' memory has a place for `slots` of them and the input's for two strips of `lines` lines or more. The strips come around again and again, a
// group stays until it has had each once, and its weights' place is then for the next one, which is loaded beside the computing and starts with
// whichever strip is there.
struct Relay {
    int lines = 0; // 0: not for this layer
    int slots = 0;
    // A strip has at least so many groups and waits for them, and one more after each 4 strips until it has all `slots`: groups that came together
    // would leave together, and then nothing computes while the next ones are loaded.
    int first = 0;
    long cost = 0; // as Plan's
};
// A run of it: 8 kernels on a strip, and what is loaded for those behind it. Places in the input's memory are atoms, which go around its end.
struct Leg {
    int group, slot, strip, at;
    int in_strip, in_at, in_surface, in_surfaces;   // these surfaces of a strip, if there are any
    int next_group, next_slot, next_row, next_rows; // these rows of a group's weights, if there are any, and with the last ones its operands
};
// Calls to(leg) for each run and returns the cost: what is loaded before a run is what the run before it leaves time for, by plan()'s estimates.
template <typename To> long legs(const Layer &l, const Relay &p, To to) {
    const int groups = l.kernels() / 8, strips = (l.h + p.lines - 1) / p.lines, rows = 8 * l.kernel_bytes() / ROW, surfaces = l.surfaces();
    const auto atoms_of = [&](int period) { return l.w * (period % strips < strips - 1 ? p.lines : l.h - (strips - 1) * p.lines); }; // of a surface
    const int jump = l.w * l.h < 128 ? l.w * l.h / 16 : 8, row_cost = ROW / 4 * 9 / 8;
    // period: of its last run; since: that in which it began to come; free: the first run whose loads may write there
    struct { int group = -1, rows = 0, left = 0, period = -1, since = 0, free = 0; } slots[8];
    int coming = -1, started = 0, through = 0, run = 0; // coming: the slot being loaded
    int in = 0, there = 0, in_at = 0, at = 0;           // the period whose strip is being loaded, how many surfaces are, and its place and this period's
    long begin = 0, end = 0, copier = 0;                // the run before's, and until when the copier has work
    for (int period = 0; through < groups; at += atoms_of(period) * surfaces, period++) for (int nth = 0;; nth++) {
        const int using_period = nth || !period ? period : period - 1; // the run before's
        if (coming < 0 && started < groups) for (int i = 0; i < p.slots && coming < 0; i++)
            if (slots[i].group < 0 && slots[i].free <= run) slots[i].group = started++, slots[i].rows = 0, slots[i].left = strips, slots[i].since = period, coming = i;
        int now = -1, last = 0; // the one that leaves first, so that its place is free early; the last period that is needed for sure
        for (int i = 0; i < p.slots; i++) if (slots[i].group >= 0) {
            const bool ready = i != coming && (slots[i].left == strips || slots[i].period != period);
            const int until = i == coming || ready ? period + slots[i].left - 1 : period + slots[i].left;
            if (until > last) last = until;
            if (ready && (now < 0 || slots[i].left < slots[now].left)) now = i;
        }
        if (now < 0 && coming >= 0 && (nth == 0 || (nth < p.first + period / 4 && nth < p.slots))) now = coming; // waits for it
        if (now < 0) break;
        Leg leg = {slots[now].group, now, period % strips, at, 0, 0, 0, 0, 0, 0, 0, 0};
        long from = copier > begin ? copier : begin, time = end - from; // the copier's until the run can begin
        const auto load = [&](int left, int each, bool all) {
            int n = all ? left : time <= 10 ? 0 : (time - 10) / each;
            if (n > left) n = left;
            if (n) time -= n * each + 10, from += n * each + 10;
            return n;
        };
        const auto load_strip = [&] {
            if (in > last && started == groups) return;
            int room = FEATURES / 8; // behind the strips from the one that the run before uses on
            for (int i = using_period; i < in; i++) room -= atoms_of(i) * surfaces;
            room = room < 0 ? 0 : room / atoms_of(in);
            const int left = (room < surfaces ? room : surfaces) - there;
            leg.in_strip = in % strips, leg.in_at = in_at, leg.in_surface = there;
            leg.in_surfaces = left <= 0 ? 0 : load(left, atoms_of(in) * 2 * 9 / 8 + jump, in == period);
            if ((there += leg.in_surfaces) == surfaces) in_at += atoms_of(in) * surfaces, in++, there = 0;
        };
        // What is needed first is loaded first: this period's strip, a group that began to come before this period, whose first run is this one's last,
        // the next strip.
        const bool late = in > period && coming >= 0 && (slots[coming].since < period || in > period + 1);
        if (!late) load_strip();
        if (coming >= 0) {
            leg.next_group = slots[coming].group, leg.next_slot = coming, leg.next_row = slots[coming].rows;
            leg.next_rows = load(rows - slots[coming].rows, row_cost, now == coming);
            if ((slots[coming].rows += leg.next_rows) == rows) coming = -1;
        }
        if (late) load_strip();
        const int atoms = atoms_of(period);
        const long can = end > from ? end : from;
        copier = can + (run ? atoms * 2 * 9 / 8 + 38 : 0), begin = can, end = can + atoms * surfaces + 20; // the output of the run before
        to(leg);
        slots[now].period = period;
        if (--slots[now].left == 0) slots[now].group = -1, slots[now].free = run + 2, through++;
        run++;
    }
    return end + l.w * p.lines * 2 * 9 / 8 + 38;
}
inline Relay relay(const Layer &l) {
    Relay best;
    if (KERNELS != 4 || l.small || l.depthwise || l.image || !l.wide() || l.kw != 1 || l.kh != 1 || l.sx != 1 || l.sy != 1 || l.left || l.right || l.top || l.bottom) return best;
    Relay p;
    p.lines = FEATURES / 2 / l.line_bytes(8), p.slots = WEIGHTS / (8 * l.kernel_bytes());
    if (p.lines > OUTS / 2 / (l.w * 8)) p.lines = OUTS / 2 / (l.w * 8);
    if (p.slots > 8) p.slots = 8;
    if (p.lines <= 0 || p.lines >= l.h || p.slots < 2 || l.weights_fit()) return best;
    for (p.first = 1; p.first <= 3 && p.first <= p.slots; p.first++) {
        p.cost = legs(l, p, [](const Leg &) {});
        if (!best.lines || p.cost < best.cost) best = p;
    }
    return best;
}

struct Plan {
    int kernels = 0; // at a time, a multiple of 8; 0: the layer cannot be split enough
    int lines = 0;   // of the output at a time
    // What a run waits for before it loads, as dma_wait. 0: nothing, so two runs in a row have each half of a memory, but for what stays in it
    // (all of the input, without half_feature). 1: that the module is through; they have each half of the output's memory only. 2: that all is
    // stored.
    int wait = 2;
    bool half_feature = false;
    // With wait 0: a run that loads weights waits as with 1, so these and the operands need no half of their memories, and a part of the
    // kernels may fill them. The runs behind it in the part load only their input, beside the one before.
    bool weights_wait = false;
    long cost = 0; // the estimate, in cycles
    Relay relay;   // with lines: this in place of all of the above
};

// The quickest, by an estimate: of the copies a word takes 9/8 of a cycle to load or store, as measured (the SDRAM's rows and
// refreshes, and where a block begins). A run's loads go on while the run before computes, and its stores while the next one does, by `wait`;
// what the first loads and the last stores has nothing beside it, so fewer runs than the memories allow are not always quicker, and the
// lines of a strip are halved while that helps.
static_assert((FEATURES & (FEATURES - 1)) == 0, "the input's memory is a ring");
inline Plan plan(const Layer &l) {
    const int ow = l.ow(), oh = l.oh();
    const long line_cost = l.image ? l.line() * l.c : l.line() * l.surfaces() * 2; // cycles to copy a line of the input
    const long steps = (long)l.kernels() / l.at_once() * l.sums() * l.turns(oh) * l.taps(), outputs = (long)ow * oh * ((l.k + 7) / 8) * 2;
    const bool resident = l.weights_fit() || l.shared(), by_strip = resident && !l.depthwise; // prepare()'s
    const int jump = l.w * l.h < 128 ? l.w * l.h / 16 : 8; // cycles from a block of the input to the next: few if both are in a row of the SDRAM
    Plan best;
    long least = 0;
    for (int k = 8; k < l.k + 8 && k <= OPERANDS / 2 && k * l.kernel_bytes() <= WEIGHTS; k += 8) for (int mode = 0; mode < 5; mode++) {
        const bool apart = mode == 4, half = mode == 0 || apart, overlap = mode < 2 || apart; // apart: weights_wait
        const long parts = (l.k + k - 1) / k;
        const long weights = l.packed((l.shared() ? k : l.kernels()) * l.kernel_bytes()) / 4;
        if (apart && (resident || parts == 1)) continue;
        if (overlap && !apart && parts > 1 && (k > OPERANDS / 4 || (!resident && k * l.kernel_bytes() > WEIGHTS / 2))) continue;
        const int in_lines = (half ? FEATURES / 2 : FEATURES) / l.line_bytes(k);
        int by_input = l.h <= in_lines ? oh : in_lines < l.kh ? 0 : (in_lines - l.kh) / l.sy + 1;
        if (l.image && l.line() * l.c > 1023) by_input = 0; // the registers of the window
        if (l.sum) by_input = k == 8 ? in_lines / 2 : 0;    // 8 channels at a time, of both tensors
        int lines = (mode < 3 ? OUTS / 2 : OUTS) / (ow * k);
        if (l.two) lines &= ~1; // an odd number only for the last ones, and then the surfaces of a run would not be one behind the other
        if (l.two && oh % 2 && k > 8) continue;
        if (lines > by_input) lines = l.two && by_input < oh ? by_input & ~1 : by_input;
        if (lines > oh) lines = oh;
        for (long before = 0; lines > 0; lines = l.two && lines > 2 ? ((lines + 1) / 2 + 1) & ~1 : (lines + 1) / 2) {
            const long strips = (oh + lines - 1) / lines, runs = parts * strips;
            if (mode == 1 && (strips > 1 || (l.depthwise && parts > 1))) break; // the input would not stay
            if (apart && strips == 1) { // every run would wait
                if (lines == 1) break;
                continue;
            }
            const bool ring = half && !l.sum && (l.depthwise ? k == 8 : l.image || l.atoms() == 1); // prepare()'s: such lines stay
            const long again = strips == 1 || ring ? 0 : (strips - 1) * (l.kh > l.sy ? l.kh - l.sy : 0); // lines two strips need
            const long times = strips == 1 || l.depthwise || resident ? 1 : parts;               // the input is loaded
            long input = times * (l.h + again) * line_cost * (l.sum ? 2 : 1);
            if (!l.image) input += input / 8; // an image's bytes come one a cycle
            const long once = mode == 1 ? input : 0; // before the first run
            const long loads = input - once + weights * 9 / 8 + runs * (50 + jump * l.atoms());
            const long stores = outputs * 9 / 8 + runs * (30 + k), computing = steps + runs * 20;
            // Of a run, or with by_strip of a strip's first, which alone loads the input.
            const long groups = by_strip && mode != 1 ? strips : runs, others = runs / groups - 1;
            const long load = loads / groups, store = stores / runs, compute = computing / runs;
            const long both = load + store, longer = compute > store ? compute : store;
            const long alone = weights * 9 / 8 / parts, beside = (loads - weights * 9 / 8) / runs + store; // a part's weights; a run's other copies
            const long cost = apart       ? parts * (alone + beside + strips * (compute > beside ? compute : beside)) + store
                              : overlap   ? once + groups * ((compute > both ? compute : both) + others * longer) + load + store
                              : mode == 2 ? groups * (load + longer + others * longer) + store
                                          : loads + stores + computing + runs * 100;
            if (best.kernels == 0 || cost < least) best.kernels = k, best.lines = lines, best.wait = overlap ? 0 : mode - 1, best.half_feature = half, best.weights_wait = apart, best.cost = least = cost;
            if (lines == (l.two ? 2 : 1) || lines == 1 || (before && cost >= before)) break;
            before = cost;
        }
    }
    const Relay other = RELAYS ? relay(l) : Relay();
    if (best.kernels && other.lines && other.cost < best.cost) best.relay = other, best.cost = other.cost;
    return best;
}

// Two layers in turns, for each 8 channels between them: a is of 1x1, and b depthwise on its output, which goes from the module straight into the
// input's memory and never to the SDRAM. b's strips of `lines` lines overlap, and a computes the lines that two of them need twice.
struct Pair {
    int lines = 0; // of b's output at a time; 0: these two cannot be a pair
    long cost = 0; // as Plan's
};
inline Pair pair(const Layer &a, const Layer &b) {
    Pair p;
    if (KERNELS != 4 || a.small || b.small || a.depthwise || a.image || a.kw != 1 || a.kh != 1 || a.sx != 1 || a.sy != 1 || a.left || a.right || a.top || a.bottom) return p;
    if (!b.depthwise || b.sum || b.pool || b.image || b.c != a.k || b.w != a.w || b.h != a.h) return p;
    const int weights = 8 * (a.kernel_bytes() + b.kernel_bytes()); // of 8 channels
    if (weights * 4 > WEIGHTS) return p; // prepare_pair() has those of up to 3 in the memory, and may begin behind another layer's
    const int ow = b.ow(), oh = b.oh(), in_lines = FEATURES / 8 / (a.w * (a.surfaces() + 1)); // of a's input and 8 channels of its output
    p.lines = b.h <= in_lines ? oh : in_lines < b.kh ? 0 : (in_lines - b.kh) / b.sy + 1;
    const int most = b.two ? OUTS / 2 / (ow * 8) & ~1 : OUTS / 2 / (ow * 8);
    if (p.lines > most) p.lines = most;
    if (b.two && p.lines < oh) p.lines &= ~1; // only the last strip may have an odd number
    if (p.lines <= 0) return p.lines = 0, p;
    const long groups = (a.k + 7) / 8, strips = (oh + p.lines - 1) / p.lines, again = (strips - 1) * (b.kh > b.sy ? b.kh - b.sy : 0);
    const bool resident = groups * weights <= WEIGHTS;
    const long steps = (a.h + again) * a.w * a.taps() * (a.kernels() / a.at_once()) + (long)b.turns(oh) * b.sums() * b.taps() * (b.kernels() / b.at_once());
    const long words = (a.h + again) * a.line_bytes(8) / 4 + (resident ? 1 : strips) * groups * weights / 4 + groups * strips * 16 + groups * 2 * ow * oh;
    const long computing = steps + groups * strips * 60, copying = words * 9 / 8 + groups * strips * 100; // a run's 30 and 50
    p.cost = computing > copying ? computing : copying;
    return p;
}

// Two layers line by line: a is depthwise with a stride of 1 along the height, and b of 1x1 on its output, of which it needs all channels at once. A line
// of a's output goes from the module straight into the input's memory, b makes its line of that, and only then a goes on. So the memory has the kh
// lines of a's input that a line needs, and the line between the layers; while b computes, the next line of the input goes where the oldest one was.
// With the lines one behind the other in the ring, the line between would be in the way of that. So they are a kh-th of the ring apart, and each surface of the
// line between is in the gap behind another of them, the ones after the first kh again behind the first.
struct Stream {
    int line = 0;    // atoms from a line of the input to the next; 0: these two cannot do this
    int between = 0; // from the oldest line to the first surface between the layers
    int surface = 0; // from a surface between the layers to the next
    int groups = 0;  // of 8 kernels of a in a run
    long cost = 0;   // as Plan's
};
inline Stream stream(const Layer &a, const Layer &b) {
    const int ring = FEATURES / 8, w = a.w, surfaces = a.surfaces(), size = w * surfaces, lines = a.kh, b_groups = b.kernels() / 8;
    Stream p;
    if (KERNELS != 4 || a.small || b.small || a.two || !a.depthwise || a.sum || a.pool || a.image || a.sy != 1 || a.ow() != w || a.oh() != a.h || !a.wide() || a.top >= lines || a.h <= lines) return p;
    if (b.depthwise || b.image || b.c != a.k || b.w != w || b.h != a.h || b.kw != 1 || b.kh != 1 || b.sx != 1 || b.sy != 1 || !b.wide()) return p;
    if (b.left || b.right || b.top || b.bottom) return p;
    if (a.kernels() * a.kernel_bytes() + b.kernels() * b.kernel_bytes() > WEIGHTS || (a.kernels() + b.kernels()) * 4 > OPERANDS * 2 || b_groups * w * 8 > OUTS / 2) return p;
    const int line = (ring + lines - 1) / lines, next = line * lines - ring; // the line behind the last: a little further than the oldest
    const int surface = line + (w - next + lines - 1) / lines, between = size + next;
    if (next >= w) return p;
    // Whether each has a place of its own.
    const auto apart = [&](int one, int some, int two, int more) { return ((two - one) & (ring - 1)) >= some && ((one - two) & (ring - 1)) >= more; };
    for (int i = 0; i <= lines; i++) {
        for (int j = i == lines; j < i && i - j < lines; j++) if (!apart(i * line, size, j * line, size)) return p;
        for (int s = 0; s < surfaces; s++) if (!apart(i * line, size, between + s * surface, w)) return p;
    }
    for (int s = 0; s < surfaces; s++) for (int t = 0; t < s; t++) if (!apart(between + s * surface, w, between + t * surface, w)) return p;
    p.line = line, p.between = between, p.surface = surface;
    p.groups = surfaces == 1 ? 1 : (OUTS / 8 - a.sums()) / surface + 1; // as far as the module's addresses of its output go
    if (p.groups > surfaces) p.groups = surfaces;
    const long computing = (long)size * b_groups + 20, load = size * 2 * 9 / 8 + 8 * surfaces + 50, store = b_groups * (w * 2 * 9 / 8 + 8) + 30;
    const long run = (long)p.groups * a.sums() * a.taps() + 20, runs = (surfaces + p.groups - 1) / p.groups;
    const long depthwise = (long)surfaces * a.sums() * a.taps() + runs * 20;
    p.cost = a.h * ((computing > load ? computing : load) + depthwise + (store > run ? store - run : 0));
    return p;
}

#ifndef EXPECTED // the host has no registers
struct Ran {
    int runs = 0;       // of the module
    uint32_t steps = 0; // cycles it computed
    bool ok = true;
};

// The registers of one run of the module.
#define CONV_REGISTERS(X) \
    X(arg_w, ARG_W) X(arg_h, ARG_H) X(arg_line, ARG_LINE) X(arg_surface, ARG_SURFACE) X(arg_atoms, ARG_ATOMS) X(arg_kernels, ARG_KERNELS) \
    X(arg_kw, ARG_KW) X(arg_kh, ARG_KH) X(arg_sx, ARG_SX) X(arg_sy, ARG_SY) X(arg_left, ARG_LEFT) X(arg_top, ARG_TOP) X(arg_ow, ARG_OW) \
    X(arg_oh, ARG_OH) X(arg_out_surface, ARG_OUT_SURFACE) X(arg_pad, ARG_PAD) X(arg_clip, ARG_CLIP) X(arg_bias_shift, ARG_BIAS_SHIFT) \
    X(arg_shift, ARG_SHIFT) X(arg_relu, ARG_RELU) X(arg_weight_row, ARG_WEIGHT_ROW) X(arg_depthwise, ARG_DEPTHWISE) X(arg_max, ARG_MAX) \
    X(arg_first_kernel, ARG_FIRST_KERNEL) X(arg_first_out, ARG_FIRST_OUT) X(arg_step_row, ARG_STEP_ROW) X(arg_corner, ARG_CORNER) X(arg_wide, ARG_WIDE) \
    X(arg_slide, ARG_SLIDE) X(arg_second, ARG_SECOND) X(dma_feature_base, DMA_FEATURE_BASE) X(dma_feature_load, DMA_FEATURE_LOAD) \
    X(dma_feature_more, DMA_FEATURE_MORE) X(dma_feature_stride, DMA_FEATURE_STRIDE) X(dma_feature_window, DMA_FEATURE_WINDOW) \
    X(dma_feature_line, DMA_FEATURE_LINE) X(dma_weight_base, DMA_WEIGHT_BASE) X(dma_weight_load, DMA_WEIGHT_LOAD) \
    X(dma_operand_base, DMA_OPERAND_BASE) X(dma_operand_load, DMA_OPERAND_LOAD) X(dma_out_base, DMA_OUT_BASE) \
    X(dma_out_store, DMA_OUT_STORE) X(dma_out_more, DMA_OUT_MORE) X(dma_out_stride, DMA_OUT_STRIDE) \
    X(dma_feature_at, DMA_FEATURE_AT) X(dma_weight_at, DMA_WEIGHT_AT) X(dma_operand_at, DMA_OPERAND_AT) X(dma_out_at, DMA_OUT_AT) \
    X(dma_wait, DMA_WAIT) CONV_INTO(X)
#if KERNELS == 4
#define CONV_INTO(X) X(dma_out_into, DMA_OUT_INTO) X(dma_weight_nibbles, DMA_WEIGHT_NIBBLES)
#else
#define CONV_INTO(X)
#endif
struct Run {
#define FIELD(R, _) uint32_t R;
    CONV_REGISTERS(FIELD)
#undef FIELD
};

// The copies of a run overlap with the runs before and after: one waits in line while the module is at another.
inline void begin() {
    while (conv_ready_read() == 0) {}
}
// In the SoC's own RAM where that has code: a CPU without a cache fetches the loop again and again, and each fetch from the SDRAM holds the copies up.
#ifndef IN_RAM
#define IN_RAM
#endif
IN_RAM __attribute__((noinline)) static uint32_t wait_for_status() {
    uint32_t status;
    while ((status = *(volatile uint32_t *)CSR_CONV_STATUS_ADDR) == 0) {}
    return status;
}
// Until all runs are through and stored.
inline void finish(Ran &ran) {
    uint32_t status;
    static uint32_t steps_before;
    status = wait_for_status();
    const uint32_t steps = conv_cycles_read();
    ran.ok &= status == 1, ran.steps += steps - steps_before, steps_before = steps;
}
inline void execute(const Run &r, Ran &ran) {
    begin();
#define WRITE(R, _) conv_##R##_write(r.R);
    CONV_REGISTERS(WRITE)
#undef WRITE
    conv_start_write(1);
    ran.runs++;
}

// Runs to execute many times: the registers whose values change from one to the next.
struct Write {
    uint32_t address, value;
};
static_assert(sizeof(Run) == (KERNELS == 4 ? 51 : 49) * 4 && CSR_CONV_DMA_OUT_STRIDE_SIZE == 1);
// Writes to `to` what `r` changes after `before`, or all of it if there is none, and `always`, the address of a register, or 0. Returns how many.
inline int record(const Run *before, const Run &r, Write *to, uint32_t always) {
    const uint32_t *const now = (const uint32_t *)&r, *const then = (const uint32_t *)before;
    int count = 0, i = 0;
#define RECORD(_, R) \
    if (!before || now[i] != then[i] || always == (uint32_t)CSR_CONV_##R##_ADDR) to[count++] = {(uint32_t)CSR_CONV_##R##_ADDR, now[i]}; \
    i++;
    CONV_REGISTERS(RECORD)
#undef RECORD
    return count;
}
inline void execute(const Write *w, int count, Ran &ran) {
    begin();
    for (const Write *const end = w + count; w != end; w++) *(volatile uint32_t *)w->address = w->value;
    conv_start_write(1);
    ran.runs++;
}

// What the last runs left, for a layer whose first run overlaps with the layer before: where the last run has its things in the module's
// memories, in bytes (the input's may go around the end), and where the last two store their output in the SDRAM.
struct Chain {
    struct Span {
        int at, size;
        bool meets(const Span &o, int memory) const {
            return size > 0 && o.size > 0 && (((o.at - at) & (memory - 1)) < size || ((at - o.at) & (memory - 1)) < o.size);
        }
    };
    struct Blocks { // `more` + 1 blocks, `stride` apart
        uint32_t base, size, more, stride;
        bool meets(const Blocks &o) const {
            if (size == 0 || o.size == 0) return false;
            for (uint32_t i = 0; i <= more; i++) for (uint32_t j = 0; j <= o.more; j++) {
                const uint32_t a = base + i * stride, b = o.base + j * o.stride;
                if (a < b + o.size && b < a + size) return true;
            }
            return false;
        }
    };
    bool any = false; // a run before
    Span feature = {}, weight = {}, operand = {}, out = {};
    Blocks last = {}, before_last = {};
};

// Puts run r, which loads `in`, behind those of `chain`, with `next` for what it has of the module's memories and stores: it waits longer if it has to.
inline void link(Chain &chain, Chain &next, const Chain::Blocks &in, bool first, Run &r) {
    if (chain.any) {
        if (first) r.dma_wait = next.out.meets(chain.out, OUTS) ? 2 : next.feature.meets(chain.feature, FEATURES) ||
            (r.dma_weight_load && next.weight.meets(chain.weight, WEIGHTS)) || (r.dma_operand_load && next.operand.meets(chain.operand, OPERANDS * 2)) ? 1 : 0;
        // With wait 0 the last two runs may not be stored yet, with 1 the last.
        if (r.dma_wait < 2 && in.meets(chain.last)) r.dma_wait = 2;
        if (r.dma_wait < 1 && in.meets(chain.before_last)) r.dma_wait = 1;
    }
    next.any = true, next.before_last = chain.last;
    next.last = {r.dma_out_base, r.dma_out_store, r.dma_out_more, r.dma_out_stride};
    chain = next;
}

// The registers that are the same for all runs of a layer.
inline Run whole(const Layer &l) {
    const int line = l.line();
    Run r = {};
    r.arg_w = r.arg_line = line, r.arg_atoms = l.atoms(), r.arg_kw = l.columns(), r.arg_kh = l.two ? 4 : l.kh, r.arg_sx = l.slide() ? 1 : l.sx, r.arg_sy = l.two ? 2 : l.sy;
    r.arg_left = l.image ? 1 - l.kw : l.left; // an image's first atom is the one that ends with the kernel's last column
    r.arg_ow = l.sums(), r.arg_slide = l.slide() ? l.sx : 0, r.arg_pad = l.pad, r.arg_clip = l.clip, r.arg_bias_shift = l.bias_shift, r.arg_shift = l.shift, r.arg_relu = l.relu;
    r.arg_depthwise = l.depthwise, r.arg_max = l.max, r.arg_step_row = line * r.arg_sy, r.arg_wide = l.wide(), r.arg_second = l.two ? l.ow() * 8 + 8 : 0;
    r.dma_feature_more = l.image ? 0 : l.atoms() - 1, r.dma_feature_stride = l.w * l.h * 8;
    r.dma_feature_line = l.left * l.c | (l.left + l.w) * l.c << 10 | line * l.c << 20;
    r.dma_out_stride = l.ow() * l.oh() * 8;
#if KERNELS == 4
    r.dma_weight_nibbles = l.small;
#endif
    return r;
}

// prepare() for a layer in the way of Relay.
template <typename To>
void prepare_relay(const Layer &l, const Relay &p, const int8_t *feature, const int8_t *weight, const int16_t *operand, int8_t *out, To to_run, Chain *chain) {
    Chain own;
    if (!chain) chain = &own;
    const Run same = whole(l);
    const int size = 8 * l.kernel_bytes();
    // It begins where the layer before has nothing, if there is such a place.
    int turn = 0;
    for (int i = 0; i < p.slots; i++) if (!Chain::Span{i * size, size}.meets(chain->weight, WEIGHTS)) { turn = i; break; }
    const int free = (chain->feature.at + chain->feature.size + 7) / 8; // atoms
    const int operands = (chain->operand.at + chain->operand.size + 31) / 32;
    int out_half = chain->out.at < OUTS / 2;
    bool first = true;
    legs(l, p, [&](const Leg &leg) {
        const auto lines_of = [&](int strip) { const int left = l.h - strip * p.lines; return left < p.lines ? left : p.lines; };
        const auto row_of = [&](int slot) { return (slot + turn) % p.slots * size / ROW; };
        const auto operand_of = [&](int slot) { return (slot + operands) % (OPERANDS / 16); }; // of 8 kernels
        const int lines = lines_of(leg.strip), atoms = l.w * lines, in = l.w * lines_of(leg.in_strip), at = (free + leg.at) & (FEATURES / 8 - 1);
        Run r = same;
        r.arg_kernels = 8, r.arg_h = r.arg_oh = lines, r.arg_surface = r.arg_out_surface = atoms, r.arg_corner = at;
        r.arg_weight_row = row_of(leg.slot), r.arg_first_kernel = operand_of(leg.slot) * 8;
        r.dma_feature_base = (uint32_t)(feature + (leg.in_surface * l.h + leg.in_strip * p.lines) * l.w * 8);
        r.dma_feature_load = leg.in_surfaces ? in * 8 : 0, r.dma_feature_more = leg.in_surfaces ? leg.in_surfaces - 1 : 0;
        r.dma_feature_at = ((free + leg.in_at + leg.in_surface * in) & (FEATURES / 8 - 1)) * 2;
        r.dma_weight_base = (uint32_t)(weight + leg.next_group * size + leg.next_row * ROW), r.dma_weight_load = leg.next_rows * ROW;
        r.dma_weight_at = (row_of(leg.next_slot) + leg.next_row) * (ROW / 4);
        r.dma_operand_base = (uint32_t)(operand + leg.next_group * 16), r.dma_operand_at = operand_of(leg.next_slot) * 8;
        r.dma_operand_load = leg.next_rows && leg.next_row + leg.next_rows == size / ROW ? 32 : 0;
        r.dma_out_at = out_half * (OUTS / 8), r.arg_first_out = out_half * (OUTS / 2);
        r.dma_out_base = (uint32_t)(out + (leg.group * l.h + leg.strip * p.lines) * l.w * 8), r.dma_out_store = atoms * 8;
        Chain next = *chain;
        next.feature = {at * 8, atoms * l.atoms() * 8}, next.weight = {row_of(leg.slot) * ROW, size};
        next.operand = {operand_of(leg.slot) * 32, 32}, next.out = {out_half * (OUTS / 2), atoms * 8}, out_half ^= 1;
        r.dma_wait = first ? 2 : 0;
        link(*chain, next, {r.dma_feature_base, r.dma_feature_load, r.dma_feature_more, r.dma_feature_stride}, first, r);
        first = false;
        to_run(r);
    });
}

// Calls to(run) for each run of the layer, in order. Runs may be kept and executed again, for other data at the same addresses.
// With `kept` the weights are in the module's memory from row weight_row on, after `load` bytes from weight went to its start
// (those of all layers, with the first; 0 for none).
// feature: w * h atoms for each 8 channels, without gaps, or the image; weight, operand and out as conv.cpp has them, for the whole layer.
// other: the second tensor of a sum.
// chain: the runs follow those of the last call with it, without a wait for the end of that layer. Without it a layer's first run waits until
// all is stored.
template <typename To>
void prepare(const Layer &l, const Plan &p, const int8_t *feature, const int8_t *weight, const int16_t *operand, int8_t *out, To to_run,
             bool kept = false, int weight_row = 0, int load = 0, const int8_t *other = nullptr, Chain *chain = nullptr) {
    if (p.relay.lines) return prepare_relay(l, p.relay, feature, weight, operand, out, to_run, chain);
    const int ow = l.ow(), oh = l.oh(), kernels = l.kernels(), line = l.line();
    Run r = whole(l);
    // Of the two loops the one over the kernels is outside, and each part's weights are copied once, or if all of them fit at once, it is inside,
    // and the input is copied once.
    const bool resident = kept || l.weights_fit(), by_strip = resident && !l.depthwise;
    int in_half = 0, weight_half = 0, operand_half = 0, out_half = 0;
    const int parts = (kernels + p.kernels - 1) / p.kernels, strips = (oh + p.lines - 1) / p.lines;
    // The input's memory is a ring (conv.cpp). With one surface in a run, what is loaded goes behind what was loaded last, and a strip loads only
    // the lines that the one before it does not have: a strip is half the memory at most, so the run before has its lines until it is through.
    const bool ring = p.wait == 0 && p.half_feature && strips > 1 && !l.sum && (l.depthwise ? p.kernels == 8 : l.image || l.atoms() == 1);
    int ring_at = 0, ring_first = 0, ring_from = 0, ring_to = 0, ring_part = -1; // atoms: the next load's place, the first line's; the lines there
    for (int i = 0; i < parts * strips; i++) {
        const int part = by_strip ? i % parts : i / strips, strip = by_strip ? i / parts : i % strips;
        const int k = part * p.kernels, y = strip * p.lines;
        const int count = kernels - k < p.kernels ? kernels - k : p.kernels;
        r.arg_kernels = count, r.arg_weight_row = (kept ? weight_row : 0) + (resident ? k * l.kernel_bytes() / ROW : 0);
        r.dma_weight_base = (uint32_t)(weight + (resident ? 0 : l.packed(k * l.kernel_bytes())));
        r.dma_weight_load = kept ? (i == 0 ? load : 0) : resident ? (i == 0 ? kernels * l.kernel_bytes() : 0) : strip == 0 ? count * l.kernel_bytes() : 0;
        if (l.shared() && !kept) r.arg_weight_row = 0, r.dma_weight_base = (uint32_t)weight, r.dma_weight_load = i == 0 ? count * l.kernel_bytes() : 0;
        r.dma_operand_base = (uint32_t)(operand + k * 2), r.dma_operand_load = i == 0 || (by_strip ? parts > 1 : strip == 0) ? count * 4 : 0;
        r.dma_out_more = (count + 7) / 8 - 1;
        if (l.depthwise) r.dma_feature_more = r.dma_out_more;
        const int lines = oh - y < p.lines ? oh - y : p.lines;
        int from = y * l.sy - l.top, to = from + (lines - 1) * l.sy + l.kh, top = 0; // lines of the input
        if (from < 0) top = -from, from = 0;
        if (to > l.h) to = l.h;
        r.arg_h = to - from, r.arg_top = top, r.arg_corner = -(top * line) - r.arg_left, r.arg_oh = l.turns(lines), r.arg_out_surface = ow * l.written(lines);
        r.arg_surface = l.image ? -l.pixels() : (to - from) * l.w; // the other atoms of a kernel's row are in front of the last
        const uint32_t base = (uint32_t)(feature + (l.depthwise ? k * l.w * l.h : 0) + from * l.w * (l.image ? l.c : 8));
        r.dma_feature_base = base;
        r.dma_feature_window = l.image ? l.c | (l.pad & 255) << 8 | (to - from) << 16 : 0;
        // The input stays if it is the last run's.
        r.dma_feature_load = part > 0 && (by_strip || strips == 1) && !l.depthwise ? 0 : l.image ? (to - from) * l.w * l.c + base % 4 : (to - from) * l.w * 8;
        r.dma_out_base = (uint32_t)(out + (k * oh + y * 8) * ow), r.dma_out_store = ow * lines * 8;
        if (l.sum) { // both strips are in the memory, one behind the other, and that is how far a kernel's rows are apart
            r.arg_kh = 2, r.arg_h = lines + 1, r.arg_line = lines * line, r.arg_step_row = line, r.arg_surface = 0;
            r.dma_feature_more = 1, r.dma_feature_stride = (uint32_t)other - (uint32_t)feature;
        }
        if (i == 0 && chain && chain->any) { // begin where the layer before has nothing, if there is such a place
            const int in = r.dma_feature_load * (r.dma_feature_more + 1);
            const auto other_half = [](const Chain::Span &used, int size, int memory) {
                return size <= memory / 2 && Chain::Span{0, size}.meets(used, memory) && !Chain::Span{memory / 2, size}.meets(used, memory);
            };
            if (ring) ring_at = ((chain->feature.at + chain->feature.size + 7) / 8) & (FEATURES / 8 - 1);
            else if (p.half_feature || strips == 1) in_half = other_half(chain->feature, in, FEATURES);
            weight_half = !kept && other_half(chain->weight, r.dma_weight_load, WEIGHTS);
            operand_half = other_half(chain->operand, r.dma_operand_load, OPERANDS * 2);
            if (p.wait < 2) out_half = other_half(chain->out, r.dma_out_store * (r.dma_out_more + 1), OUTS);
        }
        // Where things are in the module's memories: what is copied goes into the half that the run before does not use.
        const bool swap = p.wait == 0 && i > 0;
        int ring_load = 0;
        if (ring && r.dma_feature_load) {
            const int of = by_strip ? 0 : part, have = of == ring_part && from >= ring_from && from <= ring_to && to >= ring_to ? ring_to - from : 0;
            const int more = to - from - have; // lines
            ring_first = (ring_at - have * line) & (FEATURES / 8 - 1), ring_load = ring_at;
            r.dma_feature_base = base + have * l.w * (l.image ? l.c : 8), r.dma_feature_load = more * l.w * 8;
            if (l.image) r.dma_feature_window = l.c | (l.pad & 255) << 8 | more << 16, r.dma_feature_load = more ? more * l.w * l.c + r.dma_feature_base % 4 : 0;
            ring_at = (ring_at + more * line) & (FEATURES / 8 - 1), ring_from = from, ring_to = to, ring_part = of;
        }
        if (swap && p.half_feature && r.dma_feature_load && !ring) in_half ^= 1;
        if (swap && r.dma_weight_load && !p.weights_wait) weight_half ^= 1;
        if (swap && r.dma_operand_load && !p.weights_wait) operand_half ^= 1;
        if (p.wait < 2 && i > 0) out_half ^= 1;
        r.dma_feature_at = ring ? ring_load * 2 : in_half * (FEATURES / 8), r.arg_corner += ring ? ring_first : in_half * (FEATURES / 16);
        r.dma_weight_at = weight_half * (WEIGHTS / 8), r.arg_weight_row += weight_half * (WEIGHTS / 2 / ROW);
        r.dma_operand_at = r.arg_first_kernel = operand_half * (OPERANDS / 4);
        r.dma_out_at = out_half * (OUTS / 8), r.arg_first_out = out_half * (OUTS / 2);
        r.dma_wait = i == 0 ? 2 : p.weights_wait && r.dma_weight_load ? 1 : p.wait; // the first may need what the layer before stores last
        if (chain) {
            Chain next = *chain;
            // The input that is there for the run, loaded now or before; an image goes through the window, so all the place it may have.
            if (ring) next.feature = {ring_first * 8, (to - from) * line * 8};
            else if (l.image) next.feature = {(int)r.dma_feature_at * 4, p.half_feature ? FEATURES / 2 : FEATURES};
            else if (r.dma_feature_load) next.feature = {(int)r.dma_feature_at * 4, (int)(r.dma_feature_load * (r.dma_feature_more + 1))};
            if (r.dma_weight_load) next.weight = {(int)r.dma_weight_at * 4, (int)r.dma_weight_load};
            if (r.dma_operand_load) next.operand = {(int)r.dma_operand_at * 4, (int)r.dma_operand_load};
            next.out = {(int)r.dma_out_at * 4, (int)(r.arg_out_surface * 8 * (r.dma_out_more + 1))};
            const Chain::Blocks in = {r.dma_feature_base, r.dma_feature_load, r.dma_feature_more, r.dma_feature_stride};
            link(*chain, next, in, i == 0, r);
        }
        r.dma_weight_load = l.packed(r.dma_weight_load); // until here what it fills
        to_run(r);
    }
}

#if KERNELS == 4
// As prepare(), for a pair of layers. b's output may not be where a's input is, unless all of that is loaded at once.
template <typename To>
void prepare_pair(const Layer &a, const Layer &b, const Pair &p, const int8_t *feature, const int8_t *weight_a, const int16_t *operand_a,
                  const int8_t *weight_b, const int16_t *operand_b, int8_t *out, To to_run, Chain *chain = nullptr) {
    Chain own;
    if (!chain) chain = &own;
    const Run runs[2] = {whole(a), whole(b)};
    const int ow = b.ow(), oh = b.oh(), groups = (a.k + 7) / 8, strips = (oh + p.lines - 1) / p.lines;
    const int8_t *const weight_of[2] = {weight_a, weight_b};
    // The weights' memory has places for those of `room` groups of 8 kernels of a, and behind them of b, which the groups take in turn. If that
    // is all of them, they are loaded once. a's runs are long and b's short, and a's weights many: so but for the first two runs, each loads what the
    // run after the next needs, a's runs b's weights and b's runs a's. The first two also load their own.
    const int sizes[2] = {8 * a.kernel_bytes(), 8 * b.kernel_bytes()}, room = WEIGHTS / (sizes[0] + sizes[1]), uses = groups <= room ? groups : groups * strips;
    int turn = 0; // of the groups' weights: the first ones' are where the layer before has none, if there is such a place
    for (int i = 0; i + 1 < room && chain->any; i++)
        if (!Chain::Span{i * sizes[0], 2 * sizes[0]}.meets(chain->weight, WEIGHTS)) { turn = i; break; }
    const int first_turn = turn;
    // Places: a's input and its output behind it, in atoms, around the end, behind what the run before reads.
    int free = (chain->feature.at + chain->feature.size + 7) / 8;
    int slot = (chain->operand.at + chain->operand.size + 31) / 32, out_half = chain->out.at < OUTS / 2;
    for (int strip = 0; strip < strips; strip++) {
        const int y = strip * p.lines, lines = oh - y < p.lines ? oh - y : p.lines;
        int from = y * b.sy - b.top, to = from + (lines - 1) * b.sy + b.kh, top = 0; // the lines between the layers
        if (from < 0) top = -from, from = 0;
        if (to > b.h) to = b.h;
        const int atoms = (to - from) * a.w, input = free & (FEATURES / 8 - 1), between = (input + atoms * a.atoms()) & (FEATURES / 8 - 1);
        free = between + atoms;
        for (int group = 0; group < groups; group++) for (int second = 0; second < 2; second++) {
            const Layer &l = second ? b : a;
            const auto in_group = [&](const Layer &l, int group) { return l.kernels() - group * 8 < 8 ? l.kernels() - group * 8 : 8; };
            const auto place = [&](int second, int use) { return (second ? room * sizes[0] : 0) + (first_turn + use) % room * sizes[second]; }; // bytes
            const int k = group * 8, count = in_group(l, group), use = strip * groups + group;
            Run r = runs[second];
            Chain next = *chain;
            r.arg_kernels = count, r.arg_h = to - from, r.arg_surface = atoms;
            r.arg_weight_row = place(second, groups <= room ? group : use) / ROW, r.dma_weight_load = 0;
            next.weight = {place(second, groups <= room ? group : use), sizes[second]};
            if (use + 1 < uses || use == 0) { // of group use + 1 the other layer's weights, but the first two runs their own, also those of group 0
                const int of = use == 0 ? second : !second, from_use = use == 0 ? 0 : use + 1;
                const Layer &m = of ? b : a;
                r.dma_weight_base = (uint32_t)(weight_of[of] + from_use % groups * sizes[of]), r.dma_weight_at = place(of, from_use) / 4;
                r.dma_weight_load = in_group(m, from_use % groups) * m.kernel_bytes() + (use == 0 && groups > 1 ? in_group(m, 1) * m.kernel_bytes() : 0);
            }
            slot %= OPERANDS / 16;
            r.arg_first_kernel = r.dma_operand_at = slot * 8, r.dma_operand_base = (uint32_t)((second ? operand_b : operand_a) + k * 2), r.dma_operand_load = count * 4;
            next.operand = {slot * 32, count * 4}, slot++;
            r.dma_feature_base = (uint32_t)(feature + from * a.w * 8), r.dma_feature_at = input * 2;
            r.dma_feature_load = second || group > 0 ? 0 : atoms * 8;
            if (second) {
                r.arg_top = top, r.arg_corner = between - top * b.w - b.left, r.arg_oh = b.turns(lines), r.arg_out_surface = ow * b.written(lines), r.dma_feature_more = 0;
                r.dma_out_at = out_half * (OUTS / 8), r.arg_first_out = out_half * (OUTS / 2);
                r.dma_out_base = (uint32_t)(out + (k * oh + y * 8) * ow), r.dma_out_store = ow * lines * 8, r.dma_out_more = 0;
                next.feature = {between * 8, atoms * 8}, next.out = {out_half * (OUTS / 2), ow * b.written(lines) * 8}, out_half ^= 1;
            } else {
                r.arg_corner = input, r.arg_oh = to - from, r.arg_out_surface = atoms, r.dma_out_into = between * 2 << 1 | 1;
                r.dma_out_base = (uint32_t)out;
                next.feature = {input * 8, atoms * a.atoms() * 8}, next.out = {0, 0}; // it stores nothing
            }
            const bool first = strip == 0 && group == 0 && !second;
            r.dma_wait = first ? 2 : 0;
            if (first) next.weight.size = r.dma_weight_load;
            link(*chain, next, {r.dma_feature_base, r.dma_feature_load, r.dma_feature_more, r.dma_feature_stride}, first, r);
            to_run(r);
        }
    }
}

// As prepare(), for two layers line by line. b's output may be where a's input is if it begins there too, or has to be somewhere else.
template <typename To>
void prepare_stream(const Layer &a, const Layer &b, const Stream &p, const int8_t *feature, const int8_t *weight_a, const int16_t *operand_a,
                    const int8_t *weight_b, const int16_t *operand_b, int8_t *out, To to_run, Chain *chain = nullptr) {
    Chain own;
    if (!chain) chain = &own;
    const Run runs[2] = {whole(a), whole(b)};
    const int w = a.w, h = a.h, surfaces = a.surfaces(), ring = FEATURES / 8;
    const int sizes[2] = {a.kernels() * a.kernel_bytes(), b.kernels() * b.kernel_bytes()}, all = sizes[0] + sizes[1], operands = (a.kernels() + b.kernels()) * 4;
    // Both layers' weights and operands stay, behind one another, where the layer before has none if there is such a place.
    const auto place = [](const Chain::Span &used, int size, int memory) {
        return size <= memory / 2 && Chain::Span{0, size}.meets(used, memory) && !Chain::Span{memory / 2, size}.meets(used, memory) ? memory / 2 : 0;
    };
    const int weights_at = place(chain->weight, all, WEIGHTS), operands_at = place(chain->operand, operands, OPERANDS * 2);
    const int start = (chain->feature.at + chain->feature.size + 7) / 8;
    int out_half = chain->out.at < OUTS / 2, loaded = 0, count = 0; // loaded: lines of the input
    const auto at_line = [&](int y) { return (start + y * p.line) & (ring - 1); };
    const auto add = [&](Run &r, bool line) { // the next line of the input is loaded with it
        Chain next = *chain;
        r.dma_feature_load = 0;
        if (line && loaded < h) {
            r.dma_feature_base = (uint32_t)(feature + loaded * w * 8), r.dma_feature_load = w * 8, r.dma_feature_more = surfaces - 1;
            r.dma_feature_stride = w * h * 8, r.dma_feature_at = at_line(loaded++) * 2;
        }
        if (count < 2) { // a's weights and operands, then b's
            r.dma_weight_base = (uint32_t)(count ? weight_b : weight_a), r.dma_weight_load = sizes[count], r.dma_weight_at = (weights_at + (count ? sizes[0] : 0)) / 4;
            r.dma_operand_base = (uint32_t)(count ? operand_b : operand_a), r.dma_operand_load = (count ? b : a).kernels() * 4;
            r.dma_operand_at = (operands_at + (count ? a.kernels() * 4 : 0)) / 4;
        }
        r.dma_wait = count ? 0 : 2;
        next.feature = {0, FEATURES}, next.weight = {weights_at, all}, next.operand = {operands_at, operands};
        if (count == 0) next.feature = {(int)r.dma_feature_at * 4, (int)r.dma_feature_load * surfaces}, next.weight.size = sizes[0], next.operand.size = a.kernels() * 4;
        next.out = {(int)r.arg_first_out, count ? (int)(r.dma_out_store * (r.dma_out_more + 1)) : 3 * 8};
        link(*chain, next, {r.dma_feature_base, r.dma_feature_load, r.dma_feature_more, r.dma_feature_stride}, count == 0, r);
        if (count++ == 0) chain->feature = {0, FEATURES}, chain->weight.size = all, chain->operand.size = operands;
        to_run(r);
    };
    const auto depthwise = [&](int y, int group, int groups) {
        int from = y - a.top, to = from + a.kh, top = 0;
        if (from < 0) top = -from, from = 0;
        if (to > h) to = h;
        Run r = runs[0];
        r.arg_kernels = groups * 8, r.arg_h = to - from, r.arg_top = top, r.arg_line = r.arg_step_row = p.line, r.arg_surface = w, r.arg_oh = 1;
        r.arg_corner = at_line(from) + group * w - top * p.line - r.arg_left, r.arg_out_surface = p.surface;
        r.arg_weight_row = (weights_at + group * 8 * a.kernel_bytes()) / ROW, r.arg_first_kernel = operands_at / 4 + group * 8;
        r.dma_out_into = ((at_line(y - a.top) + p.between + group * p.surface) & (ring - 1)) * 2 << 1 | 1, r.dma_out_base = (uint32_t)out;
        return r;
    };
    // A run loads one line, so runs for nothing load what the first one needs before its last line. They write what is not stored, a column of it.
    const int needed = a.kh - a.top;
    for (int i = 0; i < needed - 1 || i == 0; i++) {
        Run r = depthwise(0, 0, 1);
        r.arg_ow = 3, r.dma_out_into = 0, r.arg_first_out = out_half * (OUTS / 2);
        add(r, i < needed - 1);
    }
    for (int y = 0; y < h; y++) {
        for (int group = 0; group < surfaces; group += p.groups) {
            Run r = depthwise(y, group, surfaces - group < p.groups ? surfaces - group : p.groups);
            add(r, group == 0);
        }
        Run r = runs[1];
        r.arg_h = r.arg_oh = 1, r.arg_surface = p.surface, r.arg_out_surface = w, r.arg_corner = (at_line(y - a.top) + p.between) & (ring - 1);
        r.arg_kernels = b.kernels(), r.arg_weight_row = (weights_at + sizes[0]) / ROW, r.arg_first_kernel = operands_at / 4 + a.kernels();
        r.dma_out_at = out_half * (OUTS / 8), r.arg_first_out = out_half * (OUTS / 2), out_half ^= 1;
        r.dma_out_base = (uint32_t)(out + y * w * 8), r.dma_out_store = w * 8, r.dma_out_more = b.kernels() / 8 - 1;
        add(r, false);
    }
}

// Two layers together, in the way that they can.
inline bool together(const Layer &a, const Layer &b) { return pair(a, b).lines || stream(a, b).line; }
template <typename To>
void prepare_both(const Layer &a, const Layer &b, const int8_t *feature, const int8_t *weight_a, const int16_t *operand_a,
                  const int8_t *weight_b, const int16_t *operand_b, int8_t *out, To to_run, Chain *chain = nullptr) {
    if (a.depthwise) prepare_stream(a, b, stream(a, b), feature, weight_a, operand_a, weight_b, operand_b, out, to_run, chain);
    else prepare_pair(a, b, pair(a, b), feature, weight_a, operand_a, weight_b, operand_b, out, to_run, chain);
}

inline Ran run_both(const Layer &a, const Layer &b, const int8_t *feature, const int8_t *weight_a, const int16_t *operand_a,
                    const int8_t *weight_b, const int16_t *operand_b, int8_t *out) {
    Ran ran;
    prepare_both(a, b, feature, weight_a, operand_a, weight_b, operand_b, out, [&](const Run &r) { execute(r, ran); });
    finish(ran);
    return ran;
}
#endif

inline Ran run_layer(const Layer &l, const Plan &p, const int8_t *feature, const int8_t *weight, const int16_t *operand, int8_t *out,
                     const int8_t *other = nullptr) {
    Ran ran;
    prepare(l, p, feature, weight, operand, out, [&](const Run &r) { execute(r, ran); }, false, 0, 0, other);
    finish(ran);
    return ran;
}
#endif
