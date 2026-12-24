// A layer of any size on conv.cpp's module in a LiteX SoC (scripts/veryl_litex.py, with strided copies of `feature` and `out`):
// what its memories cannot hold at once is split, by kernels and then by lines of the output. All arrays are in the SDRAM.
#pragma once
#include <stdint.h>

struct Layer {
    int w, h, c, k, kw, kh, sx, sy, left, right, top, bottom, pad, clip, bias_shift, shift;
    bool relu;
    int ow() const { return (left + w + right - kw) / sx + 1; }
    int oh() const { return (top + h + bottom - kh) / sy + 1; }
    int atoms() const { return (c + 7) / 8; }
    int kernels() const { return (k + KERNELS - 1) / KERNELS * KERNELS; }
    int kernel_bytes() const { return kw * kh * atoms() * 8; }
    int in_bytes() const { return w * h * atoms() * 8; }
    int out_bytes() const { return ow() * oh() * ((k + 7) / 8) * 8; }
    long macs() const { return (long)k * ow() * oh() * kw * kh * c; }
};

struct Plan {
    int kernels = 0; // at a time, a multiple of 8; 0: the layer cannot be split enough
    int lines = 0;   // of the output at a time
};

// The one with the least to copy and to start. A run costs about as much as copying START words.
inline Plan plan(const Layer &l) {
    const int START = 300, line = l.w * l.atoms() * 8, ow = l.ow(), oh = l.oh();
    const int in_lines = FEATURES / line;
    int by_input = l.h <= in_lines ? oh : in_lines < l.kh ? 0 : (in_lines - l.kh) / l.sy + 1;
    Plan best;
    long least = 0;
    for (int k = 8; k < l.k + 8 && k <= OPERANDS / 2 && k * l.kernel_bytes() <= WEIGHTS; k += 8) {
        int lines = OUTS / (ow * k);
        if (lines > by_input) lines = by_input;
        if (lines > oh) lines = oh;
        if (lines == 0) continue;
        const long parts = (l.k + k - 1) / k, strips = (oh + lines - 1) / lines;
        const long again = strips == 1 ? 0 : (strips - 1) * (l.kh > l.sy ? l.kh - l.sy : 0); // lines two strips need
        const long cost = (strips == 1 ? 1 : parts) * (l.h + again) * line / 4 + parts * strips * START;
        if (best.kernels == 0 || cost < least) best.kernels = k, best.lines = lines, least = cost;
    }
    return best;
}

#ifndef EXPECTED // the host has no registers
struct Ran {
    int runs = 0;       // of the module
    uint32_t steps = 0; // cycles it computed
    bool ok = true;
};

// With `kept` the weights are in the module's memory from row weight_row on, after `load` bytes from weight went to its start
// (those of all layers, with the first; 0 for none).
// feature: w * h atoms for each 8 channels, without gaps; weight, operand and out as conv.cpp has them, for the whole layer.
inline Ran run_layer(const Layer &l, const Plan &p, const int8_t *feature, const int8_t *weight, const int16_t *operand, int8_t *out,
                     bool kept = false, int weight_row = 0, int load = 0) {
    Ran ran;
    const int ow = l.ow(), oh = l.oh(), kernels = l.kernels();
    conv_arg_w_write(l.w), conv_arg_line_write(l.w), conv_arg_atoms_write(l.atoms());
    conv_arg_kw_write(l.kw), conv_arg_kh_write(l.kh), conv_arg_sx_write(l.sx), conv_arg_sy_write(l.sy);
    conv_arg_left_write(l.left), conv_arg_ow_write(ow), conv_arg_pad_write(l.pad);
    conv_arg_clip_write(l.clip), conv_arg_bias_shift_write(l.bias_shift), conv_arg_shift_write(l.shift), conv_arg_relu_write(l.relu);
    conv_dma_feature_more_write(l.atoms() - 1), conv_dma_feature_stride_write(l.w * l.h * 8);
    conv_dma_out_stride_write(ow * oh * 8);
    for (int k = 0; k < kernels; k += p.kernels) {
        const int count = kernels - k < p.kernels ? kernels - k : p.kernels;
        conv_arg_kernels_write(count);
        conv_arg_weight_row_write(kept ? weight_row + k * l.kernel_bytes() / (8 * KERNELS) : 0);
        conv_dma_weight_base_write((uint32_t)(weight + (kept ? 0 : k * l.kernel_bytes())));
        conv_dma_weight_load_write(!kept ? count * l.kernel_bytes() : k == 0 ? load : 0);
        conv_dma_operand_base_write((uint32_t)(operand + k * 2)), conv_dma_operand_load_write(count * 4);
        conv_dma_out_more_write((count + 7) / 8 - 1);
        for (int y = 0; y < oh; y += p.lines) {
            const int lines = oh - y < p.lines ? oh - y : p.lines;
            int from = y * l.sy - l.top, to = from + (lines - 1) * l.sy + l.kh, top = 0; // lines of the input
            if (from < 0) top = -from, from = 0;
            if (to > l.h) to = l.h;
            conv_arg_h_write(to - from), conv_arg_surface_write((to - from) * l.w), conv_arg_top_write(top);
            conv_arg_oh_write(lines), conv_arg_out_surface_write(ow * lines);
            conv_dma_feature_base_write((uint32_t)(feature + from * l.w * 8));
            // The input stays if it is all there.
            conv_dma_feature_load_write(k > 0 && p.lines >= oh ? 0 : (to - from) * l.w * 8);
            conv_dma_out_base_write((uint32_t)(out + (k * oh + y * 8) * ow)), conv_dma_out_store_write(ow * lines * 8);
            conv_start_write(1);
            uint32_t status;
            while ((status = conv_status_read()) == 0) {}
            ran.ok &= status == 1, ran.steps += conv_cycles_read(), ran.runs++;
            conv_dma_weight_load_write(0), conv_dma_operand_load_write(0);
        }
    }
    return ran;
}
#endif
