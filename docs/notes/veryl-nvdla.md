# An NVDLA-style convolution on the Tang Nano 20K

Experimental, and simulated only: it has not run on a board and is in no SoC. `tests/veryl/nvdla/conv.cpp` is a direct int8
convolution with bias, multiplier, shift, ReLU and saturation behind it, on the memory layouts of
[NVDLA](https://nvdla.org/)'s `nv_small`, made into a module by `scripts/pathb-veryl-emit.rb` ([veryl-hls.md](veryl-hls.md)).
It is written from NVDLA's public documentation; none of NVIDIA's RTL, headers or C model is in it, and it has not been
compared with them. It is not register or binary compatible.

NVDLA itself does not fit: a [thesis](https://webthesis.biblio.polito.it/9033) measured `nv_small` (64 multipliers, 128 KiB of
buffer) at 80,959 LUTs and 100.5 block RAMs of 36 Kbit on a ZCU102. A GW2AR-18 has 20,736 LUT4 and 46 block RAMs of 18 Kbit.

`tests/veryl/nvdla/run.sh` (6 s) compares it with a naive convolution on plain arrays: 3000 random layers for the host's build
and 1500 for the module in Verilator, each with 1, 2 and 4 kernels at a time. Everything the layouts leave open is
filled with junk. Twelve changed versions of the source, and a module made of one of them, have to fail.

## What it does

    y = sat8(relu(round(sat32(round(sum / 2**clip) + bias * 2**bias_shift) * multiplier / 2**shift)))

Rounding is to nearest, halves away from zero. Width, height, channels, kernels, kernel size, strides, padding and its value,
line and surface strides and the shifts are arguments; bias and multiplier are 16 bits for each kernel.

| Layout | Order |
| --- | --- |
| Feature cube, input and output | atoms of 8 channels, then width, height, surfaces; gaps between lines and surfaces allowed in the input |
| Weights | groups of 8 kernels, the last may be smaller; in a group 8 channels, then kernels, width, height, channels / 8 |
| Bias and multiplier | 16-bit pairs, one for each kernel |

`KERNELS` (1, 2 or 4) kernels are computed at a time, 8 channels each: 8 to 32 products a cycle.

## Cycles

`steps + 13`, checked for each layer of the test, with

    steps = kernels / KERNELS * output width * output height * kernel width * kernel height * ceil(channels / 8)

(kernels rounded up to a multiple of `KERNELS`). With channels and kernels that fill the lanes that is products / (8 * KERNELS),
the least there can be, plus 13. A 16x16x16 layer with 16 3x3 kernels and "same" padding is 73,741 cycles with 1 kernel at a
time and 36,877 with 2. Padding costs the same as input. The random layers, which seldom fill the lanes, get 6.2 products a
cycle of 8, 11.9 of 16 and 20.5 of 32. Filling the memories and reading them is not in this.

## Area

Yosys 0.72 `synth_gowin` for the module alone; the MHz from a nextpnr patched to time multipliers, with 4 KiB of features, 8 KiB
of weights and 4 KiB of output around it, one seed, asked for 48 MHz. No bitstream was tried.

| Kernels at a time | LUT4 | ALU | Flip-flops | MULT18X18 | MULT9X9 | Block RAMs of the memories | MHz |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | 2165 | 897 | 1249 | 3 | 8 | 10 | 79.0 |
| 2 | 3437 | 1241 | 1857 | 5 | 16 | 14 | 77.1 |
| 4 | 6042 | 1935 | 3071 | 9 | 32 | 22 | 76.6 |

The LiteX SoC of [veryl-fpga.md](veryl-fpga.md) takes 9871 LUT4, 1712 ALU, 4006 flip-flops, 26 block RAMs and 8 MULT18X18. By these
sums 2 kernels at a time fit beside it (40 of 46 block RAMs, about 13,300 LUT4) and 4 do not, for their 48 block RAMs: the weights
need 64 bits a cycle for each kernel, which is 4 block RAMs whatever their depth. This leaves out the bus interface and the
copiers, and the two have not been placed together.

## Not covered

- Of the convolution: dilation, Winograd, compressed weights, image input, deconvolution, batches, int16 and fp16, the input
  convertor (offset and scale) and splitting a layer that is larger than the buffers.
- Of the post-processing: bias or multiplier for each element, PReLU, tables, element-wise operations, the output's
  offset and scale.
- Pooling (PDP), normalization (CDP), reshaping (Rubik), the bridge DMA, the register interface (CSB) with its two sets of registers,
  interrupts and the memory interface.
- NVDLA computes a stripe of outputs for all kernels of a group before the next weights; this goes through one kernel (or 2 or 4)
  after the other and so needs no buffer of partial sums. The results are the same.

## Where it had to choose

- The format pages describe the full-size NVDLA (atoms of 32 bytes, groups of 32 int8 kernels, 64 channels at a time). The 8s
  here are from `nv_small`'s parameters and the
  [scalability page](https://nvdla.org/hw/v2/scalability.html), which names the sizes and not each format.
- Weights: the documentation does not fill up channels to a whole atom. Here they are filled up with zeros, and kernels to a multiple
  of `KERNELS`. So the layout is NVDLA's only where the channels are a multiple of 8 and the kernels of `KERNELS`.
- Truncation is given as `x[msb:lsb]` with `msb = lsb + output_bits`, which is one bit more than the output has. It is taken as
  a shift by `lsb`, rounded, then saturated.
- The sum is 34 bits in the documentation for int8, saturated to 32 after the truncation. Here it is 32 bits and cannot
  overflow below 2**17 weights in a kernel, more than the memories here hold, so that saturation never happens and is left out.
- The order of the post-processing (bias, then multiplier, then truncation, then ReLU) is that of the batch normalization data
  format ("add", then "multiple with the result after addition"). Whether the sum of the bias saturates to 32 bits there is not said; here it does.
- The equation of the convolution pairs the width with `r` and the height with `s`, while the kernel is R high and S wide in the
  others. Here a kernel's width goes along the input's.

## What the generator lacks

- Registers inside long arithmetic. It puts them around multipliers and in sums only, so the first version, all of the
  post-processing in one step, was at 36 MHz. The source now carries values over to the next step by hand, for 5 more cycles.
- Shifts by a variable (written as five constant ones), calls (macros here) and the type `long long`.
- An index has to be widened to `int` once and used by all lanes; widened for each lane, the loop is silently no pipeline.
