// The layers layers.cpp runs, their data, and a plain convolution of them. The host computes the answers with this too
// (-DEXPECTED: a program that writes them), so that the board gets only those.
#include "cpu.h"
#include "driver.h"

static uint32_t random_state = 1;
static uint32_t random_bits() {
    random_state ^= random_state << 13, random_state ^= random_state >> 17, random_state ^= random_state << 5;
    return random_state;
}
static int pick(int low, int high) { return low + (int)(random_bits() % (uint32_t)(high - low + 1)); }

struct Named {
    const char *name;
    Layer l;
};
//    width height channels kernels kw kh sx sy left right top bottom pad clip bias_shift shift relu
static const Named named[] = {
    {"3x3, 16 to 16 channels", {16, 16, 16, 16, 3, 3, 1, 1, 1, 1, 1, 1, 0, 0, 0, 10, true}},
    {"3x3, 1 to 8, stride 2", {28, 28, 1, 8, 3, 3, 2, 2, 1, 1, 1, 1, -128, 0, 2, 9, true}},
    {"3x3, 32 to 32", {32, 32, 32, 32, 3, 3, 1, 1, 1, 1, 1, 1, 0, 0, 0, 11, true}},   // split by lines
    {"3x3, 64 to 64", {8, 8, 64, 64, 3, 3, 1, 1, 1, 1, 1, 1, 0, 2, 0, 9, false}},     // split by kernels
    {"1x1, 64 to 64", {28, 28, 64, 64, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 9, true}},    // by both
    {"5x3, 13 to 11, stride 2 1", {40, 33, 13, 11, 5, 3, 2, 1, 2, 1, 0, 2, -5, 1, 3, 9, false}},
    {"1x1, 512 to 10", {1, 1, 512, 10, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 4, 12, false}},  // fully connected
    {"3x3, image of 1 to 16, stride 2", {28, 28, 1, 16, 3, 3, 2, 2, 1, 1, 1, 1, -128, 0, 2, 9, true, true}},
    {"3x3, image of 3 to 16", {32, 32, 3, 16, 3, 3, 1, 1, 1, 1, 1, 1, -128, 0, 2, 10, true, true}}, // split by lines
    {"3x3 depthwise, 64 channels", {16, 16, 64, 64, 3, 3, 1, 1, 1, 1, 1, 1, 0, 0, 0, 9, true, false, true}},
    {"2x2 maximum, 32 channels", {28, 28, 32, 32, 2, 2, 2, 2, 0, 0, 0, 0, 0, 0, 0, 5, false, false, true, true}},
    {"sum, 32 channels", {28, 28, 32, 32, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 10, true, false, true, false, true}},
    {"5x5, image of 1 to 32", {27, 30, 1, 32, 5, 5, 1, 1, 2, 2, 2, 2, 7, 0, 2, 9, false, true}},    // its lines at any address
    {"1x1, 8 to 64", {28, 28, 8, 64, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 5, true}}, // a step for a sum: 4 kernels at a time at most
    {"1x1, 640 to 100, 4 bits", {1, 1, 640, 100, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 2, 13, false, false, false, false, false, false, KERNELS == 4}},
    {"1x1, 600 to 88", {5, 6, 600, 88, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 2, 13, false}}, // in the way of driver.h's Relay with 4
};
static const int NAMED = sizeof named / sizeof *named;

// Layer i, whose data fill() makes next: neither depends on the layers before.
static Layer layer(int i) {
    random_state = 1 + i * 0x9e3779b9u;
    if (i < NAMED) return named[i].l;
    // Every sixth is one for Relay with 4 kernels at a time.
    while (KERNELS == 4 && i % 6 == 5) {
        Layer l{pick(1, 16), pick(2, 12), pick(200, 1000), pick(40, 120), 1, 1, 1, 1};
        l.clip = pick(0, 3), l.bias_shift = pick(0, 5), l.shift = pick(9, 14), l.relu = pick(0, 1);
        const Relay r = relay(l);
        if (l.macs() < 2000000 && r.lines && r.cost <= plan(l).cost) return l; // the same ones with RELAYS=0
    }
    for (;;) {
        const bool image = pick(0, 1), depthwise = !image && pick(0, 1);
        Layer l{pick(1, 40), pick(1, 40), pick(1, image ? 4 : 40), pick(1, 40), pick(1, 5), pick(1, 5), pick(1, 3), pick(1, 3)};
        l.left = pick(0, l.kw - 1), l.right = pick(0, l.kw - 1), l.top = pick(0, l.kh - 1), l.bottom = pick(0, l.kh - 1);
        l.pad = pick(-128, 127), l.clip = pick(0, 3), l.bias_shift = pick(0, 5), l.shift = pick(5, 12), l.relu = pick(0, 1), l.image = image;
        if (depthwise) l.depthwise = true, l.k = l.c, l.max = pick(0, 1);
        if (depthwise && pick(0, 1)) l.pool = true;
        l.small = KERNELS == 4 && i % 4 == 3 && !l.pool;
        l.two = KERNELS == 4 && i % 2 == 0 && l.depthwise && !l.sum && !l.max;
        if (l.two) l.pool = false, l.kw = l.kh = 3, l.sy = 1, l.left = pick(0, 2), l.right = pick(0, 2), l.top = pick(0, 2), l.bottom = pick(0, 2);
        if (depthwise && pick(0, 2) == 0) l.sum = true, l.max = false, l.kw = l.kh = l.sx = l.sy = 1, l.left = l.right = l.top = l.bottom = 0;
        if (l.left + l.w + l.right >= l.kw && l.top + l.h + l.bottom >= l.kh && l.macs() < 1000000 && plan(l).kernels) return l;
    }
}

// Two layers for driver.h's prepare_both(), behind two of five layers i with 4 kernels at a time: b takes a's output. Its data are fill()'s for a
// and then for b, whose input is a's output.
static bool paired(int i) { return KERNELS == 4 && (i % 5 == 4 || i % 5 == 2); }
static void layers(int i, Layer &a, Layer &b) {
    random_state = 7 + i * 0x9e3779b9u;
    while (i % 5 == 2) { // a Stream
        const int w = pick(1, 112), h = pick(3, 24), k = pick(1, 64);
        const bool three = pick(0, 2);
        a = Layer{w, h, k, k, three ? 3 : pick(1, 5), three ? 3 : pick(2, 5), 1, 1};
        a.left = pick(0, a.kw - 1), a.right = a.kw - 1 - a.left, a.top = pick(0, a.kh - 1), a.bottom = a.kh - 1 - a.top;
        a.depthwise = true, a.max = pick(0, 3) == 0;
        b = Layer{w, h, k, pick(1, 40), 1, 1, 1, 1};
        for (Layer *l = &a; l; l = l == &a ? &b : nullptr) l->pad = pick(-128, 127), l->clip = pick(0, 3), l->bias_shift = pick(0, 5), l->shift = pick(5, 12), l->relu = pick(0, 1);
        if (stream(a, b).line && (i % 3 == 0 || w * a.surfaces() > 200) && a.macs() + b.macs() < 1000000) return;
    }
    for (;;) {
        const int w = pick(1, 40), h = pick(1, 40), k = pick(1, 40);
        const bool three = pick(0, 1);
        a = Layer{w, h, pick(1, i % 2 ? 40 : 200), k, 1, 1, 1, 1};
        b = Layer{w, h, k, k, three ? 3 : pick(1, 5), three ? 3 : pick(1, 5), pick(1, 3), pick(1, 3)};
        b.left = pick(0, b.kw - 1), b.right = pick(0, b.kw - 1), b.top = pick(0, b.kh - 1), b.bottom = pick(0, b.kh - 1);
        b.depthwise = true, b.max = pick(0, 3) == 0;
        if (three && !b.max && pick(0, 2)) b.two = true, b.sy = 1;
        for (Layer *l = &a; l; l = l == &a ? &b : nullptr) l->pad = pick(-128, 127), l->clip = pick(0, 3), l->bias_shift = pick(0, 5), l->shift = pick(5, 12), l->relu = pick(0, 1);
        if (b.left + w + b.right < b.kw || b.top + h + b.bottom < b.kh || a.macs() + b.macs() > 1000000) continue;
        const int lines = pair(a, b).lines;
        if (lines && (i % 3 == 0 || lines < b.oh())) return; // most are split
    }
}

static int inputs(const Layer &l) { return l.in_bytes() * (l.sum ? 2 : 1); } // the second tensor of a sum is behind the first
// The weights go to `weight` a byte each, or with l.small and not `bytes` as they are in the SDRAM.
static void fill(const Layer &l, int8_t *feature, int8_t *weight, int16_t *operand, bool bytes = false) { // feature: null if it is there
    int count = 0;
    const auto put = [&](int v) {
        if (l.small) v = ((v & 15) ^ 8) - 8;
        if (!l.small || bytes) weight[count] = v;
        else weight[count / 2] = count % 2 ? (weight[count / 2] & 15) | v * 16 : v & 15;
        count++;
    };
    for (int i = 0; feature && i < inputs(l); i++) feature[i] = random_bits() >> 8;
    int column, channel;
    static int rows[4][8][3];
    for (int group = 0; group < l.kernels(); group += 8)
        for (int a = 0; a < l.atoms(); a++)
            for (int rs = 0; rs < l.step_rows() * l.columns(); rs++)
                for (int slot = group; slot < group + l.slots(group); slot++)
                    for (int b = 0; b < 8; b++) if (l.two) { // the upper line's three are new ones, and the lower line's those of the row before
                        const int v = b < 3 && rs < 3 && slot < l.k ? random_bits() >> 8 & 255 : 0;
                        put(b < 3 ? (rows[rs][slot % 8][b] = v) : b > 3 && b < 7 && rs > 0 ? rows[rs - 1][slot % 8][b - 4] : 0);
                    } else put(!l.weight_at(group, slot, a, rs, b, column, channel) ? 0 : l.pool ? 1 : random_bits() >> 8 & 255);
    for (int k = 0; k < l.kernels(); k++) operand[2 * k] = pick(-300, 300), operand[2 * k + 1] = pick(1, 20);
}

// Of weights as the SDRAM has them those that the module works with.
[[maybe_unused]] static void unpack(const Layer &l, const int8_t *weight, int8_t *to) {
    for (int i = 0; i < l.kernels() * l.kernel_bytes(); i++) to[i] = !l.small ? weight[i] : ((weight[i / 2] >> i % 2 * 4 & 15) ^ 8) - 8;
}

static int64_t divide(int64_t v, int n) { // by 2**n to nearest, halves away from zero
    const int64_t half = n ? (int64_t)1 << (n - 1) : 0;
    return v < 0 ? -((-v + half) >> n) : (v + half) >> n;
}

// One layer the usual way, on the same layouts.
static void plain(const Layer &l, const int8_t *feature, const int8_t *weight, const int16_t *operand, int8_t *out,
                  const int8_t *other = nullptr) {
    const int ow = l.ow(), oh = l.oh();
    for (int k = 0; k < l.k; k++) {
        const int group = k & ~7, in_group = l.slots(group);
        const int8_t *w0 = weight + group * l.kernel_bytes() + l.slot_of(k) * 8;
        // An image's weight of row r, column s and channel c: the row's last is at the end of its atom.
        auto image_sum = [&](int r, int s, const int8_t *pixel) {
            const int back = l.kw - 1 - s, a = back / l.pixels(), end = 8 - back % l.pixels() * l.c;
            const int8_t *w = w0 + (a * l.kh + r) * in_group * 8 + end - l.c;
            int32_t sum = 0;
            for (int c = 0; c < l.c; c++) sum += (pixel ? pixel[c] : l.pad) * w[c];
            return sum;
        };
        for (int oy = 0; oy < oh; oy++)
            for (int ox = 0; ox < ow; ox++) {
                int32_t sum = l.max ? INT32_MIN : 0;
                // depthwise: the first of its slot with wide, and with slide a row's three there, the last first; else its own in its slot
                const int8_t *w = l.wide() ? weight + group * l.kernel_bytes() + k % 8 * 8 : w0 + k % 8;
                for (int r = 0; l.depthwise && r < l.rows(); r++)
                    for (int s = 0; s < l.kw; s++) {
                        const int y = oy * l.sy - l.top + (l.sum ? 0 : r), x = ox * l.sx - l.left + s;
                        const int in = y < 0 || y >= l.h || x < 0 || x >= l.w ? l.pad : (l.sum && r ? other : feature)[((k / 8 * l.h + y) * l.w + x) * 8 + k % 8];
                        const int by = l.slide() ? w[r * in_group * 8 + 2 - s] : w[(r * l.kw + s) * in_group * 8];
                        sum = !l.max ? sum + in * by : in * by > sum ? in * by : sum;
                    }
                w = w0;
                for (int r = 0; l.image && r < l.kh; r++)
                    for (int s = 0; s < l.kw; s++) {
                        const int y = oy * l.sy - l.top + r, x = ox * l.sx - l.left + s;
                        sum += image_sum(r, s, y < 0 || y >= l.h || x < 0 || x >= l.w ? nullptr : feature + (y * l.w + x) * l.c);
                    }
                for (int c = 0; !l.image && !l.depthwise && c < l.c; c += 8) {
                    const int some = l.c - c < 8 ? l.c - c : 8;
                    for (int r = 0; r < l.kh; r++)
                        for (int s = 0; s < l.kw; s++, w += in_group * 8) {
                            const int y = oy * l.sy - l.top + r, x = ox * l.sx - l.left + s;
                            if (y < 0 || y >= l.h || x < 0 || x >= l.w) {
                                for (int i = 0; i < some; i++) sum += l.pad * w[i];
                            } else {
                                const int8_t *f = feature + ((c / 8 * l.h + y) * l.w + x) * 8;
                                for (int i = 0; i < some; i++) sum += f[i] * w[i];
                            }
                        }
                }
                int64_t v = divide(sum, l.clip) + operand[2 * k] * ((int32_t)1 << l.bias_shift);
                v = divide(v * operand[2 * k + 1], l.shift);
                if (l.relu && v < 0) v = 0;
                out[((k / 8 * oh + oy) * ow + ox) * 8 + k % 8] = v < -128 ? -128 : v > 127 ? 127 : v;
            }
    }
}

#if defined EXPECTED && !defined NET
#include <cstdio>
#include <vector>
int main() {
    for (int i = 0; i < LAYERS; i++) {
        const Layer l = layer(i);
        if (!plan(l).kernels) return std::fprintf(stderr, "layer %d does not fit\n", i), 1;
        std::vector<int8_t> feature(inputs(l)), weight(l.kernels() * l.kernel_bytes()), out(l.out_bytes());
        std::vector<int16_t> operand(l.kernels() * 2);
        fill(l, feature.data(), weight.data(), operand.data(), true);
        plain(l, feature.data(), weight.data(), operand.data(), out.data(), feature.data() + l.in_bytes());
        std::fwrite(out.data(), 1, out.size(), stdout);
        if (!paired(i)) continue;
        Layer a, b;
        layers(i, a, b);
        feature.resize(inputs(a)), weight.resize(a.kernels() * a.kernel_bytes()), operand.resize(a.kernels() * 2);
        fill(a, feature.data(), weight.data(), operand.data());
        std::vector<int8_t> between(a.out_bytes());
        plain(a, feature.data(), weight.data(), operand.data(), between.data());
        weight.resize(b.kernels() * b.kernel_bytes()), operand.resize(b.kernels() * 2), out.assign(b.out_bytes(), 0);
        fill(b, nullptr, weight.data(), operand.data());
        plain(b, between.data(), weight.data(), operand.data(), out.data());
        std::fwrite(out.data(), 1, out.size(), stdout);
    }
}
#endif
