// The layers of a network that the module cannot run, which scripts/onnx-nvdla.rb leaves to the CPU: a table for each value, a convolution with
// dilations or groups, a sum with broadcasting and an average that leaves the padding out. All in integers: the CPU has no FPU. Tensors are as
// the module puts them out, [channel / 8][row][column][8], but the network's input of up to 4 channels, which is [row][column][channel].
#pragma once
#include <stdint.h>

enum CpuOp { CPU_NONE, CPU_TABLE, CPU_CONV, CPU_ADD, CPU_AVERAGE };
struct Cpu {
    int op;                 // CPU_NONE: a layer of the module
    int image, image_b;     // the input, and a sum's other one, is the network's image
    int c, h, w, cb, hb, wb; // their channels, rows and columns; b's may be 1, for broadcasting
    int kw, kh, sx, sy, dx, dy, left, top, right, bottom, group;
    int za, zb, zo, low, high, shift; // zero points, the output's range and the multipliers' shift
    const int8_t *weight;      // CPU_CONV: [kernel][c / group][kh][kw]; CPU_TABLE: the output of each input, from -128 on
    const int32_t *multiplier; // for each kernel, or one; CPU_ADD: a's and b's
    const int64_t *offset;     // what is added, times 2**shift, for each kernel
};

// One channel of a tensor: the value of row y and column x is at p[y * row + x * step]. The loops below step a pointer: the CPU's multiplications
// are slow.
struct CpuPlane {
    const int8_t *p;
    int step, row;
};
static inline CpuPlane cpu_plane(const int8_t *p, int image, int c_all, int h, int w, int c) {
    if (image) return {p + c, c_all, w * c_all};
    return {p + c / 8 * h * w * 8 + c % 8, 8, w * 8};
}
// v / (count * 2**shift) to nearest, halves to even, as onnxruntime rounds.
static inline int64_t cpu_round(int64_t v, int count, int shift) {
    const int64_t den = (int64_t)count << shift;
    int64_t q, r;
    if (count == 1) q = v >> shift, r = v - q * den; // no division: the CPU does that in software
    else {
        q = v / den, r = v - q * den;
        if (r < 0) q--, r += den;
    }
    return q + (2 * r > den || (2 * r == den && (q & 1)));
}
static inline int8_t cpu_store(const Cpu &n, int64_t v) {
    v += n.zo;
    return v < n.low ? n.low : v > n.high ? n.high : v;
}

// k kernels or channels of ow x oh out of a, and b.
static inline void cpu_run(const Cpu &n, int k, int ow, int oh, const int8_t *a, const int8_t *b, int8_t *out) {
    for (int i = 0; i < ow * oh * ((k + 7) / 8) * 8; i++) out[i] = 0;
    const int per = n.op == CPU_CONV ? n.c / n.group : 0, kernels = n.op == CPU_CONV ? k / n.group : 1;
    const int8_t *weights = n.weight;
    for (int c = 0, first = 0, of_group = 0; c < k; c++) {
        const CpuPlane in = cpu_plane(a, n.image, n.c, n.h, n.w, n.op == CPU_CONV ? 0 : c);
        const CpuPlane other = n.op == CPU_ADD ? cpu_plane(b, n.image_b, n.cb, n.hb, n.wb, n.cb == 1 ? 0 : c) : CpuPlane{};
        const CpuPlane to_plane = cpu_plane(out, 0, k, oh, ow, c);
        int8_t *to_row = const_cast<int8_t *>(to_plane.p);
        const int8_t *in_row = in.p, *other_row = other.p;
        for (int y = 0; y < oh; y++, to_row += to_plane.row) {
            int8_t *to = to_row;
            for (int x = 0; x < ow; x++, to += 8) {
                if (n.op == CPU_TABLE) *to = n.weight[in_row[x * in.step] + 128];
                else if (n.op == CPU_ADD) {
                    const int va = in_row[x * in.step] - n.za, vb = other_row[n.wb == 1 ? 0 : x * other.step] - n.zb;
                    *to = cpu_store(n, cpu_round((int64_t)va * n.multiplier[0] + (int64_t)vb * n.multiplier[1] + n.offset[c], 1, n.shift));
                } else if (n.op == CPU_AVERAGE) {
                    const int top = y * n.sy - n.top, left = x * n.sx - n.left;
                    const int y0 = top < 0 ? 0 : top, y1 = top + n.kh > n.h ? n.h : top + n.kh;
                    const int x0 = left < 0 ? 0 : left, x1 = left + n.kw > n.w ? n.w : left + n.kw;
                    int sum = 0, count = 0;
                    const int8_t *row = in.p + y0 * in.row;
                    for (int iy = y0; iy < y1; iy++, row += in.row)
                        for (int ix = x0; ix < x1; ix++) sum += row[ix * in.step] - n.za, count++;
                    if (count == 0) count = 1;
                    *to = cpu_store(n, cpu_round((int64_t)sum * n.multiplier[0] + n.offset[c] * count, count, n.shift));
                } else {
                    // the padding is the real 0, the zero point: what is outside the input adds nothing
                    const int top = y * n.sy - n.top, left = x * n.sx - n.left;
                    const int8_t *w = weights;
                    int32_t sum = 0;
                    for (int i = 0; i < per; i++) {
                        const CpuPlane from = cpu_plane(a, n.image, n.c, n.h, n.w, first + i);
                        const int8_t *row = from.p + top * from.row;
                        for (int r = 0, iy = top; r < n.kh; r++, iy += n.dy, row += n.dy * from.row, w += n.kw) {
                            if (iy < 0 || iy >= n.h) continue;
                            for (int s = 0, ix = left; s < n.kw; s++, ix += n.dx)
                                if (ix >= 0 && ix < n.w) sum += (row[ix * from.step] - n.za) * w[s];
                        }
                    }
                    *to = cpu_store(n, cpu_round((int64_t)sum * n.multiplier[c] + n.offset[c], 1, n.shift));
                }
            }
            in_row += in.row;
            if (n.op == CPU_ADD && n.hb != 1) other_row += other.row;
        }
        if (n.op == CPU_CONV) {
            weights += per * n.kh * n.kw;
            if (++of_group == kernels) of_group = 0, first += per;
        }
    }
}
