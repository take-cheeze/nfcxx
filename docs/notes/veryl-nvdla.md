# An NVDLA-style convolution on the Tang Nano 20K

Experimental. It runs in the LiteX SoC of [veryl-fpga.md](veryl-fpga.md) on the board. `tests/veryl/nvdla/conv.cpp` is a direct int8
convolution with bias, multiplier, shift, ReLU and saturation behind it, on the memory layouts of
[NVDLA](https://nvdla.org/)'s `nv_small`, made into a module by `scripts/pathb-veryl-emit.rb` ([veryl-hls.md](veryl-hls.md)).
It is written from NVDLA's public documentation; none of NVIDIA's RTL, headers or C model is in it, and it has not been
compared with them. It is not register or binary compatible.

NVDLA itself does not fit: a [thesis](https://webthesis.biblio.polito.it/9033) measured `nv_small` (64 multipliers, 128 KiB of
buffer) at 80,959 LUTs and 100.5 block RAMs of 36 Kbit on a ZCU102. A GW2AR-18 has 20,736 LUT4 and 46 block RAMs of 18 Kbit.

`tests/veryl/nvdla/run.sh` (7 s) compares it with a naive convolution on plain arrays: 3000 random layers for the host's build
and 2500 for the module in Verilator, each with 1, 2 and 4 kernels at a time. Everything the layouts leave open is
filled with junk. 27 changed versions of the source, and a module made of one of them, have to fail.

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

With `depthwise` each group of 8 kernels takes the next surface as its input. A kernel whose only weights that are not 0 are those of its
own channel is then a depthwise convolution, and with weights of 1 and a multiplier and shift for 1 / (width * height) the average of a
pooling. With `max` too, the maximum of the products takes the place of their sum: a maximum pooling. All of these compute `KERNELS`
products a cycle, not 8 times as many, or with `wide` 8.

### 8 kernels a step

With `KERNELS` 4, `wide` computes the sums of all 8 kernels of a group at once: 64 products a cycle, not 32, with 32 more multipliers. A row
of the weights' memory then has 64 bytes, 8 channels of each of the 8 kernels, and half as many rows: the same block RAMs. With `depthwise`
it is 8 products a cycle, not 4: the first multiplier of each kernel takes the kernel's own channel of the atom, and its weight is the first
of the kernel's 8 bytes. Without `wide` the second half of a row is not used.

Only the sums are there 8 times. Rounding, bias, multiplier and the output's memory stay for 4: the last four kernels' sums go through them a step
behind the first four's, while the next sums begin. So a sum has to take two steps or more; `driver.h` does without `wide` for kernels of 1x1 with
8 channels or less or depthwise. A run takes one cycle more.

### A row of a depthwise kernel a step

A depthwise layer read 9 atoms for an output of a 3x3 kernel, one a cycle, and used 8 of the 64 multipliers: 2.6 of the 7.2 million cycles
that the module computed in for MobileNetV2. The memory has one atom a cycle, but with a stride of 1 two of a kernel row's three were read for
the output before. So with `slide` (its value is the stride along a line; `wide`, `depthwise` and a kernel of 3x3) a step is for a row of the
kernel: the module goes along the columns of the input, for each through the kernel's 3 rows, and keeps the atoms of the last 6 steps in registers.
The second and third multiplier of each kernel take the kernel's channel of 3 and 6 steps before, the same line one and two columns to the
left, so their weights are the second and third byte of the kernel's 8, the last column first. Nothing else is new: `kw` and `sx` are 1 and
`ow` counts columns of the input, (outputs of a line - 1) * stride + 3, and the output's address goes on only behind a column in which a
kernel ends. The sum of another column (the first two of a line, and those between two kernels with a stride) is stored where the next one
goes, which overwrites it. A line of w outputs takes 3 * (w + 2) steps with a stride of 1 and not 9 * w, and 3 * (2 * w + 1) with 2.

`driver.h` takes it for every depthwise convolution or average of 3x3 (`Layer::slide`). The sums of the 8 kernels no longer choose between
one product and 8: without `slide` the weights of the other two multipliers are 0 as those behind them.

(Before the rows were wider, `wide` was for weights of 4 bits, two kernels' in a byte. It was as quick as this is with 8 bits, and cost accuracy:
below.)

## Cycles

`steps + 13`, checked for each layer of the test, with

    steps = kernels / KERNELS (8 with wide) * output width * output height * kernel width * kernel height * ceil(channels / 8)

(kernels rounded up to a multiple of `KERNELS`; with `slide` the columns of the input that it goes along take the place of output width *
kernel width). With channels and kernels that fill the lanes that is products / (8 * KERNELS),
the least there can be, plus 13. A 16x16x16 layer with 16 3x3 kernels and "same" padding is 73,741 cycles with 1 kernel at a
time and 36,877 with 2. Padding costs the same as input. The random layers, which seldom fill the lanes, get 5.2 products a
cycle of 8, 9.4 of 16 and 17.9 of 32. Filling the memories and reading them is not in this.

## Area

Yosys 0.72 `synth_gowin` for the module alone; the MHz from a nextpnr patched to time multipliers, with 4 KiB of features, 8 KiB
of weights and 4 KiB of output around it, one seed, asked for 48 MHz. This is the first version, without `depthwise`,
`max` and `weight_row`.

| Kernels at a time | LUT4 | ALU | Flip-flops | MULT18X18 | MULT9X9 | Block RAMs of the memories | MHz |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | 2165 | 897 | 1249 | 3 | 8 | 10 | 79.0 |
| 2 | 3437 | 1241 | 1857 | 5 | 16 | 14 | 77.1 |
| 4 | 6042 | 1935 | 3071 | 9 | 32 | 22 | 76.6 |

The weights need 64 bits a cycle for each kernel, which is 4 block RAMs whatever their depth.

## In the SoC

`CONV=N` with `CPU=1` or `TTY=` for `tests/veryl/litex/run.sh` puts the module with N kernels at a time into the LiteX SoC, with the
copies over the SDRAM's port, and runs `tests/veryl/nvdla/layers.h`: 12 layers with a name and 48 random ones, against answers the
host computed. `tests/veryl/nvdla/driver.h` is what runs a layer. What the memories cannot hold at once it splits, by kernels and by
lines of the output, the way that copies least. Each surface of a strip of lines is a block of its own in the SDRAM, so the copier
of `scripts/veryl_litex.py` now does several blocks a fixed distance apart (`strided`).

On the board, all 60 layers right with 2 and with 4 kernels at a time (the latter on two placements). Cycles of the 48 MHz clock from the
SDRAM and back, all but making the plan. The registers of a layer's runs are computed in them, too:

| Layer | 2 kernels | products a cycle | 4 kernels | products a cycle | 4, copying while it computes | products a cycle |
| --- | --- | --- | --- | --- | --- | --- |
| 16x16, 3x3, 16 to 16 channels | 44,089 | 13.37 | 25,658 | 22.98 | 26,458 | 22.29 |
| 32x32, 3x3, 32 to 32 | 617,098 | 15.29 | 323,947 | 29.13 | 303,252 | 31.11 |
| 8x8, 3x3, 64 to 64 | 163,684 | 14.41 | 89,442 | 26.37 | 80,179 | 29.42 |
| 28x28, 1x1, 64 to 64 | 233,787 | 13.73 | 136,244 | 23.56 | 111,781 | 28.72 |
| 40x33, 5x3, 13 to 11, stride 2 and 1 | 133,236 | 10.62 | 73,848 | 19.17 | 65,451 | 21.62 |
| 28x28, 3x3, 1 to 8, stride 2 | 13,814 | 1.02 | 10,277 | 1.37 | 11,078 | 1.27 |
| 28x28, 3x3, image of 1 to 16, stride 2 | 10,066 | 2.80 | 7,734 | 3.64 | 7,217 | 3.91 |
| 32x32, 3x3, image of 3 to 16 | 61,021 | 7.24 | 37,560 | 11.77 | 30,266 | 14.61 |
| 27x30, 5x5, image of 1 to 32 | 78,232 | 8.28 | 47,532 | 13.63 | 37,314 | 17.36 |
| 16x16, 3x3 depthwise, 64 | 87,397 | 1.68 | 51,534 | 2.86 | 43,157 | 3.41 |
| 28x28, maximum of 2x2, 32 | 25,937 | 0.96 | 19,626 | 1.27 | 14,054 | 1.78 |
| 1x1, 512 to 10 (fully connected) | 5,254 | 0.97 | 5,422 | 0.94 | 5,956 | 0.85 |

The most is 16 and 32, but 2 and 4 for the depthwise ones. A layer with 1 channel that is no image uses one of the 8 products of each kernel. A fully connected layer is all copying: each
weight is used once. A plain C++ convolution on the SoC's CPU takes 12,564,000 cycles for the first layer.

| The SoC with | LUT4 | ALU | Flip-flops | Block RAMs of 46 | MULT18X18 | MULT9X9 | MHz |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 2 kernels at a time | 11,715 | 2,250 | 5,386 | 42 | 8 | 16 | 60.2 |
| 4 kernels at a time | 14,353 | 2,768 | 6,626 | 46 | 12 | 32 | 53.3 |
| the same, copying while it computes | 14,507 | 2,780 | 7,498 | 46 | 12 | 32 | 55.7 |
| the same, at 63 MHz (below) | 14,753 | 2,764 | 7,754 | 46 | 12 | 32 | 69.2 |
| with `wide` | 16,598 | 3,080 | 8,660 | 46 | 12 | 64 | 60.8 |
| the same with the lite CPU (below) | 15,963 | 3,020 | 8,337 | 40 | 8 | 64 | |
| 8 kernels of 8 bits a step, rows of 64 bytes of weights | 16,388 | 3,036 | 8,608 | 40 | 8 | 64 | |

The MHz are nextpnr's estimate, which leaves the multipliers out. The memories hold 8 KiB of input, 8 KiB of weights for each kernel at a time, 64
kernels' bias and multiplier and 8 KiB of output. With 4 kernels at a time the output had 4 KiB and the SoC's own RAM 4 instead of 8 for these
rows; the 6 block RAMs that the lite CPU and the weights' 32-bit pieces left are now 8 KiB more of input, 16 in all, and 4 more of output
(below), so every block RAM is in use again: nextpnr counts 14,941 LUT4, 3,030 ALU and 9,054 flip-flops with them, and 15,000, 3,032 and 9,042
before. `slide` is 635 LUT4 and 581 flip-flops more: 15,583, 3,062 and 9,639.

## Copying while it computes

The copier loads the next run and stores the one before while the module computes (`overlap` of `add_kernel`,
[veryl-fpga.md](veryl-fpga.md)). Two runs in a row then need different places in the memories. The driver gives them each a half: of the output's
memory always, and of the others if both runs load them. What stays for several runs stays where it is. The module's arguments `corner`,
`weight_row`, `first_kernel` and `first_out` say where a run's data begin.

Halves make more runs and copy more lines twice. So `plan()` estimates the time of a layer for each way to split it, with one of

- all copies at the same time as the computing, in halves of the memories; or with all of the input staying, if it fits,
- the output stored while the next run loads and computes, but loads that wait for the run before, with half the output's memory only,
- one after the other, with the whole memories,

and takes the least. A layer that needs one run, or few, can be a little slower than before, by what the longer estimate and the wait at its
end cost: the fully connected one above. The first run of a layer always waits until the layer before is stored, which may be its input.

### Where the module waits

Of MobileNetV2's 10.6 million cycles with 4 kernels at a time the module computed in 7.2. Counters in the copier (in simulation, not kept) said
what it waited for in the other 3.3: for a load in 2.9 of them, for a store in 0.3, for the CPU in 0.1. A word took 1.14 cycles to load and
1.37 to store. Three things were behind the loads:

- A line of the input of a layer of 1x1 with many channels (56x56x144, 7x7x960) filled the 8 KiB, or more than half. Then there is no second
  half to load the next strip into while this one is computed.
- Where neither the weights nor the input fit at once, the input is loaded again for each part of the kernels: 40 times for 7x7x320 to 1280.
- `plan()` took the fewest runs that the memories allow. What the first run loads and the last one stores has no computing beside it, so
  with few runs much of a layer is not overlapped: ResNet-8 was slower with larger memories.

So with 4 kernels at a time the input's memory has 16 KiB and the output's 8 (`run.sh`), and `plan()` has a run's times in its estimate: a
run takes the longer of its computing and of the copies beside it, the first load and the last store are alone, a word costs 9/8 of a cycle to
load and 11/8 to store (9/8 since the copier reads the runs' registers, below), and it halves the lines of a strip while that makes the estimate less. Where a layer's weights stay in the module only
a strip's first run loads the input, which the estimate has as well. In simulation, MobileNetV2:

| | Cycles |
| --- | --- |
| 8 kernels a step for the first layer too | 10,607,896 |
| 16 KiB of input | 9,800,378 |
| and 8 KiB of output | 9,592,882 |
| and the new estimate | 9,166,755 |

Twice the operands' memory changed nothing.

### The CPU's reads of the SDRAM

A word took 1.14 cycles to load and 1.37 to store because of the CPU. It read the registers of each run from a list in the SDRAM, two words
a register, while the copier was at it, and LiteDRAM lets a waiting read in after 32 writes at most: the SDRAM turns around, reads a word
of another row and turns back, about 10 cycles in which the copier's requests wait. Counters in the copier's store (in simulation, not kept),
for an image of MobileNetV2: 1,724,194 words in 2,249,958 cycles, with 47,566 such waits of 484,554 cycles together. (With the list in the
SoC's own RAM ResNet-8 took 276,607 cycles and not 287,763, but only a small network's fits there. Half as many words, with the register in a
byte of each, were slower: the lite CPU shifts a bit a cycle, and reads a byte from the SDRAM as it does a word.)

So the copier reads the list itself (`list_base` and `list_pairs` in `scripts/veryl_litex.py`): when a run has begun it reads the pairs of
address and value of the next one in one go, a word a cycle, and writes them to the registers over the CSR bus, in the cycles in which the
CPU does not; the write of `start` is one of them, and the last pair says how many the run after has. The CPU writes where a layer's list
begins and waits for the status. The same store then took 1,853,341 cycles, 1.07 a word.

A first version, with a FIFO for the writes and the arguments' registers readable as they were, had 16,008 LUT4, 3,144 ALU and 85 RAM16, and
nextpnr found no placement for it. Now the arguments' registers can only be written, as the copier's, a write waits in one register (the CPU's
bridge is never at the registers in two cycles in a row), and where the next run's pairs begin is what the copier's address was left at:
15,521 LUT4, 3,060 ALU and 9,737 flip-flops, 62 LUT4 less than before it and 98 flip-flops more.

Two smaller things in `plan()` and `prepare()` with it:

- A layer of 1x1 from 960 channels at 7x7 has neither its input nor its weights in the module at once, and needs the whole of the weights'
  memory for 32 kernels. With `weights_wait` a run that loads weights waits for the module, so it needs no half of that memory, and the
  runs behind it in that part of the kernels load their input beside the one before: the input is loaded 5 times and not 10.
- All kernels of a pooling or a sum have the same weights (`Layer::pool`). Only the first part's are loaded, and every part uses them: the
  average at the end of MobileNetV2 loaded 125,440 words of ones.

In simulation, MobileNetV2:

| | Cycles |
| --- | --- |
| with `slide` | 8,278,296 |
| `weights_wait` | 8,167,716 |
| the copier reads the list | 7,755,078 |
| a pooling's weights once | 7,624,926 |
| a register and not a FIFO for the writes | 7,603,529 |

### The input's memory is a ring

Of the 7.6 million cycles the module then computes in 5.73 and has nothing to do in 1.86 (counters in the copier, in simulation): 1.76 of
them it waits for what it loads, 0.05 for a run's registers and 0.04 for the store before. The copier itself loses little: without the first
layer, whose image comes a byte a cycle, it loads 3,514,888 words in 3,829,138 cycles, 1.09 a word, of which 0.07 are cycles in which the
SDRAM's controller takes no request and 0.02 the wait for a block's last words. So what is left is how many words there are:

| waits for its loads | cycles |
| --- | --- |
| the last layer, 1.28 MB of weights | 320,901 |
| the first 12 layers, of 112x112 and 56x56, mostly the depthwise ones, whose copies take longer than their sums | 702,902 |
| the four 1x1 layers of 7x7 from 576 or 960 channels: a part's weights fill their memory, so they are loaded while nothing computes | 231,724 |
| the other 47 layers | 509,378 |

A strip of a 3x3 layer has two lines of the strip before it, or one with a stride of 2, and loaded them again: 6 lines for 4 in the second
layer. `conv()` now takes the place of an atom modulo the memory's size (`FEATURES`, a power of 2), so the memory is a ring; the SoC did not
get larger. Where a run has one surface (a depthwise layer 8 channels at a time, or 8 channels or less), `prepare()` puts what a run loads
behind what the run before loaded, and a strip loads only the lines the one before does not have. A strip is half the memory at most, as
before, so the lines of the run that still computes are not written. MobileNetV2 loads 118,944 words less, all in depthwise layers: 7,494,842
cycles in simulation, 7,487,802 on the board (124.8 ms at 60 MHz).

Two builds asked for 60 MHz, seeds 2 and 4, have 59.5 by the analyser. On the board both had the 60 layers with the SDRAM's test and 8 images
of MobileNetV2 25 times right, seed 2 also 200 images of ResNet-8 20 times (263,201 cycles) and seed 4 1000 images of digits 50 times (10,664).

### A layer begins in the one before

A layer's first run waited until all of the layer before was stored, and loaded 237,000 words with nothing beside it in all of MobileNetV2.
With a `Chain`, `prepare()` knows where the last run has its things in the module's memories and where the last two store their output.
It begins the layer in the halves the last run does not use, if what is loaded fits there, and gives the first run the shortest wait that is
right: 2 if its output would lie over output not stored yet, or if it loads what the last run stores; 1 if it loads over what the
module still reads, or what the run before the last stores; else 0. A second run is looked at in the same way, as with wait 0 the layer
before may still have a store to do. The firmware (`cnn.cpp`) gives the copier one list for the whole network; `TIMES=1` waits after each
layer as before and prints a time for each. Of MobileNetV2's 64 first runs 23 have wait 0, 15 wait 1 and 26 wait 2. On the board:

| | before | with it |
| --- | --- | --- |
| MobileNetV2 | 7,487,802 | 7,461,650 |
| ResNet-8 | 263,201 | 253,562 |
| digits | 10,664 | 10,146 |

What was left for MobileNetV2 is words: in the first layers and the last, copies alone take longer than the sums.

### Two layers in turns

16 of MobileNetV2's layers are of 1x1 and make 6 times as many channels as they get, and a depthwise layer takes these. What is between
the two was the largest tensor around, stored and loaded again. But 8 channels of it need only 8 kernels of the first layer, and the second makes
its own 8 channels from only those. So the two take turns (`Pair` and `prepare_pair()` in `driver.h`): a run of the 1x1 layer for 8 kernels, one of
the depthwise layer for the same 8, and so on. The first one's input stays in the module's memory for all of them, and between them is a place for 8
channels, no more.

The module writes that place itself. Its writes to `out` are words of 32 bits, as the copier's to `feature` are, so a run can send them into that memory
instead, from a place on that `dma_out_into` has (`into` of `add_kernel`). `conv.cpp` is the same. The copier uses the same port, but a run
after such a one loads no input, so there is nothing to arbitrate.

If the input does not fit with that place, `prepare_pair()` goes by strips of the second layer's output, and the lines between the layers that two
strips need are computed twice: 1.24 times as many as there are at 112x112, 1.25 at 56x56, 1.14 at 28x28 and at 14x14 with 96
channels, 1.07 to 1.11 for those three with a stride of 2, and none twice in the seven pairs whose input fits. The runs of the 1x1 layer are long and have large weights, those of the depthwise layer are short, at 7x7 189
cycles against 980 for the 1x1 layer's; so each run loads weights for the layer of the run before it, a turn ahead, and the large ones come while
the long run computes. Before that the pairs at 7x7 were slower than the layers on their own (174,951 cycles, 156,759 and now 147,749).

`cnn.cpp` makes a pair where nothing else reads what is between the two, the estimates say that it is quicker, and the output does not lie over the
input, which `onnx-nvdla.rb` now sees to. `PAIRS=0` makes none. MobileNetV2 copies 3.35 million words an image, not 5.18, in 4836 runs, not 3324.
In simulation, with a wait after each pair:

| pairs of layers | on their own | in turns | of that computing |
| --- | --- | --- | --- |
| 112x112, 16 to 96 channels, stride 2 | 793,976 | 662,943 | 611,520 |
| 56x56, 24 to 144 | 442,523 | 410,069 | 391,392 |
| the same, stride 2 | 340,003 | 296,924 | 277,452 |
| 28x28, 32 to 192, two | 353,374 | 311,113 | 297,312 |
| the same, stride 2 | 134,363 | 119,165 | 112,032 |
| 14x14, 64 to 384, four | 526,499 | 454,118 | 435,840 |
| 14x14, 96 to 576, two | 518,347 | 506,775 | 492,480 |
| the same, stride 2 | 236,263 | 219,373 | 208,440 |
| 7x7, 160 to 960, three | 470,297 | 443,271 | 431,640 |

The whole network takes 7,080,800 cycles in simulation, 7,468,444 with `PAIRS=0`, and 7,078,468 on the board, 118.0 ms at 60 MHz: 8 images 25 times, all
outputs exact.

The SoC has 85 LUTs more in Yosys's count (11,881) and 26 flip-flops. Of four seeds asked for 60 MHz the second found no legal placement, and the others have
62.6, 61.9 and 60.0 by the analyser. The first of them, which looks the best, sent nothing at all on the board, in two tries with a good build between them. Why is
not known. The analyser cannot follow all of nextpnr's long wires and takes the ends behind them as without delay: 336 in that
build, more than in any of ten others (159 to 260). So a seed has to run on the board before it is one to use; `run.sh` now takes 3.

`layers.cpp` has 12 random pairs behind its layers, most of them in several strips. ResNet-8 has no pairs and takes 255,065 cycles on the board, where it
took 253,562; in simulation it is 12 more than before, so that may be where its data are in the SDRAM's rows. (The same build
took 253,614 with the firmware of the next section, in which nothing is new for this network but its size.)

The layers' own times are now within a few percent of their computing but for the last one, whose weights take 321,602 cycles longer to load than it
computes, the 1x1 layer from 960 to 320 channels (102,338) and three like it, which are next, and the first two after the image (122,834), which are a
depthwise layer and a 1x1 layer that makes fewer channels: such two have all channels between them, not 8, and so are no pair here.

### Groups of kernels relieve one another

A 1x1 layer from 960 channels at 7x7 has 7680 bytes of weights for 8 kernels and 6720 of input for a line. The module's memories hold four such
groups of kernels and two lines, so the layer went four groups at a time: their weights, then all lines, and nothing computed while the next
four groups were loaded.

Now the lines come around again and again (`Relay` and `legs()` in `driver.h`). A group begins with whichever line is there, stays until it has had each
once, and then only its own place is free, for the next group, which is loaded while the other three compute. For that the groups must not leave together, so
the layer begins with one to three of them and takes one more after each 4 lines. The input's memory is a ring of 2.4 lines here, and the copier
loads into what is free of it, up to the line after the next. `legs()` goes through all runs with an estimate of when the copier and the module are busy
and gives each run what the one before leaves time for: first the line that is needed next, or the weights of a group that has to begin before it. It gives the
estimate for `plan()` too, which takes the way with the smaller one. `RELAYS=0` takes none. It is driver only; the SoC is the same.

In simulation, with a wait after each layer:

| layer | before | groups in relay | of that computing |
| --- | --- | --- | --- |
| 14x14, 576 to 96 channels, two | 373,382 | 357,847 | 343,728 |
| 7x7, 576 to 160 | 103,492 | 78,052 | 71,760 |
| 7x7, 960 to 160, two | 341,008 | 277,409 | 239,400 |
| 7x7, 960 to 320 | 338,588 | 265,733 | 239,400 |

A line is loaded for four groups at most, so with 960 channels the copier has work for as long as the module, and what is left is mostly the beginning, with fewer groups.
The whole network takes 6,904,644 cycles in simulation, 7,081,169 with `RELAYS=0`, and 6,902,276 on the board, 115.0 ms at 60 MHz: 8 images 25 times on each of two
builds (seeds 3 and 4), all outputs exact, as in the 60 layers and the pairs.

`tests/veryl/nvdla/run.sh` goes through the runs of 500 random layers of this kind without the module (`relay.cpp`): each has to read what it needs, and no load may
write what the run before reads. Three changed versions have to fail. Nine of the 60 layers of `layers.h` are in this way with 4 kernels at a time. (The 600 to 88
channels one takes 590,148 cycles there, 25,245 of them computing: the CPU goes through `legs()` while it runs. A network's list of runs is made before.)

### Two layers line by line

MobileNetV2 begins with a depthwise layer of 3x3 on 112x112x32 and one of 1x1 to 16 channels on its output. Turns as above are for a 1x1 layer in front of a
depthwise one; here the 1x1 layer needs all channels between them at once, and 112x112x32 do not fit. But it needs one line of them only, and the depthwise
layer three of its input. So the module now computes a line of the first layer into the input's memory, 8 or 16 channels a run, then that line of the second
layer in one run, which is all that is stored, while the copier loads the line of the input after the next (`Stream` and `stream()` in `driver.h`). What is
between the two never goes to the SDRAM. The lines of the input go around the ring, and the line between lies in the gaps that its surfaces leave.
The second layer's output may take the place of the first one's input, as it does in this network: each line of it is written after the last run that reads the input there.

| 112x112, in simulation | one after the other | line by line | of that computing |
| --- | --- | --- | --- |
| depthwise 3x3 of 32 channels, 1x1 to 16 | 378,962 | 275,614 | 258,632 |

It takes 6,806,814 cycles for the network in simulation and 6,805,187 on the board, 113.4 ms at 60 MHz: 8 images 25 times, all outputs exact.
It is driver only again. `PAIRS=0` takes neither this nor the turns. `relay.cpp` goes through the runs of 300 random pairs of this kind too, half of them with the output over
the input, and three more changed versions have to fail. 12 of the 24 pairs that follow the 60 layers of `layers.h` with 4 kernels at a time are such ones.

### Weights of 4 bits for the last layer

The last layer of MobileNetV2 has 1280 x 1000 weights and uses each once: 320,000 words, a cycle each at best, for 21,875 cycles of computing. No order of the runs
helps there, only fewer bytes. With `Layer::small` (4 kernels at a time) the weights are of 4 bits in the SDRAM, and the copier makes two bytes' worth of each byte, 64 bits
of the weights' memory a cycle instead of 32 (`nibbles` in `scripts/veryl_litex.py`). The module sees bytes as before.

A network stays an ordinary int8 one in ONNX: `scripts/onnx-nvdla.rb` stores a layer so if all its weights are from -8 to 7, unless it is depthwise. `narrow_last()` in
`quantize.py` makes them so for a last Gemm: the scale of each kernel with the least change of its weights, GPTQ, and a bias that keeps the outputs' means, with the
100 images that onnxsim calibrates with (`mobilenet.py ... narrow`). Such a layer takes no part in turns, line by line or relays, so for others it need not pay.

| MobileNetV2 | weights of 8 bits | last layer 4 bits |
| --- | --- | --- |
| the last layer, in simulation | 343,510 | 178,245 |
| the network, in simulation | 6,806,814 | 6,641,613 |
| the network, on the board | 6,805,187 | 6,640,037 |
| right of 2825 images, onnxruntime | 2225 | 2225 |

The same answer for 2783 of the 2825; 15 were right only with 8 bits and 15 only with 4. On the board that is 110.7 ms at 60 MHz, 8 images 25 times on each of two
builds (seeds 1 and 4), all outputs exact, and the 60 layers and the 24 pairs on three (seed 5 too). ResNet-8, whose weights stay of 8 bits, takes 253,476 cycles.
The SoC has 16,980 LUTs with this and seed 3, 64 more than without. Of seeds 1 to 5 all but 3 reach 60 MHz by the analyser (61.3, 61.2, 57.2, 60.2, 60.9), so `run.sh` takes 1 now.

### Two lines of a depthwise output at a time

With `slide` a step takes a kernel's row of 3 weights, and 3 of the 8 multipliers of a kernel. Two lines of the output one below the other have two of their three rows of
the input in common, so with `second` (`Layer::two`; `slide` with a stride of 1 along the height, 4 kernels at a time) the module goes through 4 rows of a column and
computes both: 4 steps for two outputs and not 6. The weights of a row are there twice in a step, bytes 0 to 2 for the upper line and 4 to 6, those of the row before,
for the lower one, whose sums have adders of their own. The four halves of the two atoms of the output go through the rounding one in each of the 4 steps. `second` is how far the lower
line's outputs are behind the upper one's. An odd number of lines computes one more, behind the last, which is not stored.

`onnx-nvdla.rb` takes it for the depthwise layers of a stride of 1 along the height that are behind a 1x1 one, so in turns with it or alone. Line by line (`Stream`) needs one line at a time.

| MobileNetV2 in simulation, a layer after the other | a line at a time | two |
| --- | --- | --- |
| cycles | 6,672,608 | 6,509,871 |
| of those computing | 5,984,796 | 5,808,888 |

(Without the two cycles more a run that came later, below.)

The module alone is 829 LUT4, 330 ALUs and 615 flip-flops larger. The chip was full, so on the board the CPU is LiteX's `minimal` VexRiscv now, without a cache for
its instructions: about 875 LUT4, 214 ALUs and 2 block RAMs less than `lite`. Three things came with that:

- The list of the runs is made on the host (`tests/veryl/litex/runs.cpp`), as this CPU did not get through it within the simulator's 400 million cycles. The firmware only puts the real addresses in.
- The loop that waits for the end is in the SoC's own RAM. In the SDRAM its fetches held the copies up: ResNet-8 took 260,821 cycles, and 253,799 so.
- The bus of the instructions has a register on the way back too, as that of the data. Without it the longest path was the CPU's, up to 19.9 ns.

It fitted, but not well. Of the builds with that register one, of seed 1 and with 62.2 MHz by the analyser, had 20 of 200 answers of MobileNetV2 wrong on the board, though it had passed
the 60 layers, the pairs and ResNet-8, and seeds 4 and 6 (56.9 and 57.4 MHz) gave no answers. In simulation all was right, for the same images too, and on the board layer by layer.
What was wrong in those builds is not known; the module's paths, up to 16.3 ns, were longer than in any build before. So these were made shorter:

- The 32 bits times 16 of the scaling took two multipliers and an adder in one path, and a negation of 48 bits behind it. Now the factors are made positive before, the
  halves are multiplied apart, and their sum has a step of its own.
- `scripts/veryl-dsp-registers.rb` puts the registers behind all 72 multipliers into their DSP blocks (`OUT_REG`), 1276 flip-flops. The way to a flip-flop goes through the LUT beside it,
  so each of these had cost a LUT: of the chip's 20,736 places about all were taken, and with 256 more such flip-flops no seed of six could be placed.
- nextpnr knows no times for a multiplier that uses its register and does not look at what follows. With the sum of 8 products there the longest paths were 17 to 19 ns, so products are added
  in pairs first, a step more, and nothing long is behind a multiplier.

A run takes 2 cycles more, 9,000 of the network's 6.5 million. The module's own longest path is 13.7 ns in the build of seed 1.

On the board MobileNetV2 takes 6,486,608 cycles and not 6,640,037, 108.1 ms at 60 MHz: 8 images 100 times on each of two builds (seeds 1 and 5), all outputs exact, and on each ResNet-8, 200 images 20 times (253,823 cycles). The 60 layers and the 24 pairs are right too, but as seen above they do not tell a bad build from a good one: a new SoC wants MobileNetV2 as well. Of seeds 1 to 6, 1, 4 and 5 have 64.6, 58.3 and 61.7 MHz by the analyser, and 2, 3 and 6 found no legal placement: so seed 1 again.

## An image as the input

An image has 1 to 4 channels a pixel, so that most of an atom of 8 would be empty. With `Layer::image` the input is the plain bytes
`[row][column][channel]`, and the copier (`window` of `add_kernel` in `scripts/veryl_litex.py`) makes an atom of each pixel of a line and its
padding: the pixel's channels are at the end, and those of the pixels before it in front. A step then takes 8 / channels weights of a
kernel's row and not one: all 3 of a 3x3 kernel on a grey image. A row that needs more takes the atoms before, which the module sees as
other surfaces, so it has nothing for this. The copier makes a byte a cycle, while the weights already come.

Strips of an image overlap as those of other inputs do, and with one line of the output a strip a kernel of 3x3 with a stride of 2 copied 3 lines for 2 new
ones. For the first layer of MobileNetV2 (224x224x3) that was 225,000 cycles of the copier for a picture of 150,528 bytes, and more with the stores than the module's
302,736 steps. Now the lines stay in the ring (`ring` in `driver.h`'s `prepare()`), with the padding the window makes: 306,557 cycles for the layer and not 343,657. Nothing
of the hardware is different.

The module computes 6 steps for the 27 weights of such a kernel, as an atom has 2 pixels of 3 channels and a third in part. 4 would do, with the missing bytes from the atoms held
for `slide`. Simulated with 4 steps (and wrong outputs) the layer takes 342,015 cycles without the ring and 267,277 with it: then the copier is the
limit again. That is 0.6 % of the network for more logic in front of the multipliers, and was left out.

## Clock

At 48 MHz one placement of an earlier version had 2 of 1000 images of the network below wrong, by 1, and a while later 12 %; another had none.
nextpnr said 56.5 MHz. The analyser of [gowin-rs-flow](https://github.com/ciniml/gowin-rs-flow), which knows the multipliers' delays, said 38
for it: the module multiplied two pairs of arguments, and loop logic reached the row's address through one of those multipliers. (The
placement without wrong images had the same path and 37 MHz: an estimate for the worst chip.) The driver now passes the products. Since then
the analyser gives 52 MHz for two placements, and both had 50,000 images right in a row. So `PASSES=1000` with `IMAGES=50` is what
to run on a new build, not the images once.

The SoC runs at 63 MHz with the module now (`CLOCK=N` for another), 21/16 of the 48 before; the times in milliseconds on this page are for 48 where
nothing else is said. Two things were in the way:

- The longest path was that of the rounding constant, `(1 << clip) / 2`, computed from the arguments and added to the sum in one step. It is
  in a register now. The longest ones since are the SDRAM controller's and the CPU's. The analyser gives 67.2 and 64.8 MHz for two placements.
- The SDRAM's clock left too little time for what is read ([veryl-fpga.md](veryl-fpga.md)). No tool here checks that, and the failure needed
  busy multipliers and the CPU at the SDRAM at once. So the test of the layers on the board ends with that (`stress()` in `layers.cpp`), 110
  million cycles.

| An image, 4 kernels at a time | Cycles at 48 MHz | ms | Cycles at 63 MHz | ms |
| --- | --- | --- | --- | --- |
| the digit network | 19,876 | 0.41 | 19,917 | 0.32 |
| ResNet-8 | 495,602 | 10.3 | 497,008 | 7.9 |
| MobileNetV2 | 16,752,256 | 349 | 16,769,523 | 266 |

All outputs were what the host computed. 2 kernels at a time have not been on the board at 63 MHz.

### The lite CPU and the clock with 4 kernels at a time

With `wide` the SoC could seldom be placed: of 8 seeds, 2. The chip has 24 blocks for multipliers, and one holds 2 MULT18X18 or 4 MULT9X9, not
both kinds. The 64 MULT9X9 need 16 blocks. The 12 MULT18X18 (8 of the module, 4 of the CPU) fit into 6, but nextpnr puts them where the wires are
short, often one to a block, and does not move them when the small ones find no place. Giving them places beforehand fails too: it does not
place the cells that belong to a multiplier with it. 4-bit products of LUTs cost 1,900 LUT4 for half of them.

So `run.sh` took LiteX's `lite` VexRiscv for 4 kernels at a time (on the board `minimal` since "Two lines of a depthwise output at a time"; `CPU_VARIANT=standard` for the other): it multiplies with an adder, a bit a
cycle, which leaves 8 MULT18X18, and then the small ones have their 16 blocks wherever those are. It is 400 LUT4 smaller and has no
data cache, so 6 block RAMs are free again. Two things came with it:

- Without the data cache the answer of the bus goes through the CPU to its next fetch in the same cycle: 17 to 19 ns with the bus's arbiter and
  decoder before it. `soc.py` gives the CPU's data bus a register on the way back for this variant, a cycle for each access.
- The CPU's own longest path, from the address it adds to the next fetch, is 15 to 18 ns, and so are the SDRAM controller's, by the placement.
  The analyser's figures for all builds with this CPU, in MHz:

  | Asked for | 4 bits, two kernels in a byte | 8 kernels of 8 bits a step | and 16 KiB of input, 8 of output | and `slide` | and the list read by the copier |
  | --- | --- | --- | --- | --- | --- |
  | 63 | 62.3, 62.0, 66.2; one seed not routed in 45 minutes | | | | |
  | 60 | 68.0, 65.5, 69.5 | 56.9, 56.9, 57.8 | 62.3, 62.2, 62.7, 60.9 | 63.0, 62.8 | 60.0, 61.6, 58.6, 61.7 (seeds 1 to 4) |
  | 57 | | | | | 59.8, 55.0 (seeds 1 and 2) |
  | 54 | | 54.2, 63.3 | 65.9, 61.6 | | |

  The longest path of the last column is the SDRAM controller's in all of them, from a bank's open row through the choice of the next command
  back to that bank's queue, and how long it is depends on the placement more than on what was asked for: nextpnr does not get to 60 by its
  own count in any of them (54.8 to 57.5). So `run.sh` asked for 60 and for seed 2 with 4 kernels at a time, which had 61.6 (3 now, "Two layers in turns"), and another
  version of the SoC wants the analyser's word on its seeds again.

  nextpnr's own estimate does not help to choose: it was 53.8 for the build of 69.5 and 61.7 for one of 56.9. So `run.sh` asked for 54 MHz with 4
  kernels at a time. With the larger memories (the last column; "Where the module waits") all four seeds reached 60, which it asks for now
  (`CLOCK=N` for another); why they place better is not known. LiteDRAM's `cmd_buffer_buffered` gave 61.9 and 58.2 for 60.

The copier's requests to the SDRAM's port also go through a buffer now (`stream.Buffer`), as the path from LiteDRAM's grant through `ready` back
into the copier was 17.5 ns in one placement.

The networks do not notice the CPU: it writes registers and waits. MobileNetV2, then with 4 bits in all layers of 1x1, took 10,135,355 cycles an image with it
and 10,144,226 with the standard one, ResNet-8 490,445 and 490,013. What the CPU computes itself is almost 3 times slower (the first layer of the test in
plain C++: 47.1 million cycles, not 16.8).

On the board, all as the host computed:

- with 4 bits, the build for 63 MHz that reached them: 60 layers and the test of the SDRAM, ResNet-8 200 images 20 times, MobileNetV2 in three
  versions 8 images 25 times, 50,000 images of digits; the three for 60 MHz: the layers and the test of the SDRAM on each, and one of the networks
  on each;
- with 8 kernels of 8 bits a step, two of the builds for 60 MHz, which the analyser has at 57: the layers and the test of the SDRAM on both,
  ResNet-8 200 images 20 times on both, MobileNetV2 8 images 25 times on one and 50,000 images of digits on the other; the two for 54 MHz:
  the layers and the test of the SDRAM on both, ResNet-8 200 images 20 times on one, 50,000 images of digits and MobileNetV2 8 images 25 times
  on the other;
- with 16 KiB of input and 8 of output, the two builds for 54 MHz: the layers and the test of the SDRAM on both, ResNet-8 200 images 20 times and
  MobileNetV2 8 images 25 times on one, 50,000 images of digits and MobileNetV2 8 images 25 times on the other; the two for 60 MHz: the same;
- with `slide`, two builds for 60 MHz: the same;
- with the list read by the copier, seeds 2 and 4 for 60 MHz: the same. (Two builds of the version with the FIFO, which the analyser has at
  59.7 and 57.5: the layers and the test of the SDRAM on both, ResNet-8 200 images 20 times and MobileNetV2 8 images 25 times on one, 50,000
  images of digits on the other.)

`run.sh` has Yosys leave out the wide multiplexers (`-nowidelut`): with them it makes shifts by a variable shallower and several times as large,
7165 LUT4 for the module and not 4548, and one version could not be placed at all.

## A network

`CNN=DIR`, with the MNIST files in DIR, trains a small network (`tests/veryl/nvdla/cnn_model.py`, numpy, 20 s), makes it int8 and runs it on
the SoC, a layer after the other (`tests/veryl/litex/cnn.cpp`): three 3x3 convolutions of stride 2 with 16, 32 and 32 kernels, then 10
kernels of 4x4. It gets 9889 of the 10000 test images right, 9891 in float32. On the board, with 4 kernels at a time, all outputs of the
first 1000 images are what exact integer arithmetic gives (987 right). Cycles of the 48 MHz clock for an image:

| | Cycles | Computing | Products |
| --- | --- | --- | --- |
| 28x28x1, an image, to 14x14x16 | 4,133 | 2,408 | 28,224 |
| to 7x7x32 | 8,951 | 7,084 | 225,792 |
| to 4x4x32 | 5,694 | 4,664 | 147,456 |
| to 10 | 1,096 | 206 | 5,120 |
| all | 19,876 (0.41 ms) | 14,362 | 406,592 |

A plain C++ convolution on the SoC's CPU takes 14,353,000. In the simulation it is 39,000 cycles with 2 kernels at a time and 67,700 with 1.
The 20 KB of weights fit into the module's 32 with 4 kernels at a time: they are copied with the first image and stay, since a layer's weights
may begin at any row (`weight_row`).

Earlier the CPU made an atom of each pixel and a step took one of them: 32,354 cycles an image, 15,730 of them for that and layer 0.

onnxruntime, which scales in float32, answers 18 of the 10000 images with an output that is off by 1.

## From ONNX

`scripts/onnx-nvdla.rb [--kernels=N] MODEL.onnx OUTDIR` makes the driver's layers, their weights and operands of a quantized network, in either
format onnxruntime's quantizer writes (`QLinearConv` and the like, or `DequantizeLinear` and `QuantizeLinear` around float operators), with int8 or
uint8 activations and one scale for all weights or one for each kernel. The model is read by uop's importer (`hir::Graph::from_onnx`, through
`scripts/uopgen/onnx2hir.cpp`), so that the module and uop's CPU and GPU back ends take the same models with the same shapes and types, in either format. A model that `hir` does
not take is read by the converter's own reader, which it says. Both readers give the same files (`tests/veryl/nvdla/onnx.sh`). Running what the module does not take on the CPU through `hir` is not done. It takes a network of:

- `Conv` (also depthwise), `Gemm` and `MatMul` by constants; a fully connected layer is a convolution as large as its input,
- `MaxPool`, `AveragePool`, `GlobalAveragePool`,
- `Add` of two tensors of one shape, so residual connections; a tensor may have several uses,
- behind each the addition of a constant, `Relu` and `Clip`, which become the bias and the saturation,
- `Flatten` and `Reshape` to a vector, which cost nothing. A `Softmax` or `ArgMax` at the end is left to the CPU.

**Layers for the CPU.** What the module cannot run but integers can do is a layer of the network that the CPU runs (`tests/veryl/nvdla/cpu.h`), with
layers of the module before and behind: `Sigmoid` and `Tanh` (a table of 256 bytes, so any function of one value would do), convolutions with dilations or
with groups other than depthwise, `Add` with broadcasting, and averages that leave the padding out. Its weights, multipliers and offsets are arrays in
`net.h`. `runs.cpp` ends the copier's list of runs before such a layer and begins another behind it, so `cnn.cpp` waits for the module, flushes the data
cache, computes and starts the module again. It is slow: the VexRiscv of `CONV=4` has no data cache, and on a small test network the CPU's layers are
most of the time (32 million cycles an image for two dilated convolutions, 8 million with the standard CPU of `CONV=1`, in simulation). Not measured on the
board.

Anything else is refused with a reason: other branches, weights with a zero point. An input of 1 to 4 channels has to go into a convolution, as an image.

The module needs nothing new for a sum: it is a depthwise convolution with a kernel of two rows, one in each tensor. The copier puts a strip of
both behind each other into the feature memory, as if they were two of a layer's surfaces, and the kernel's rows are a strip apart instead of a
line. The two weights are the whole numbers up to 127 whose ratio is nearest to that of the tensors' scales.

Pooling with a window of more than 64 pixels goes along the rows first and then along the columns, since a window takes 8 bytes of weights for
each pixel and channel. That is exact for a maximum; an average is rounded once more.

The output's zero point is a part of the bias. The bias has 16 bits and a shift, the scale 16 bits and a shift, and the shifts are for a whole
layer; the script prints what that can change of an output, for each layer. onnxruntime also scales in float32 and rounds halves to even, not
away from zero. `tests/veryl/nvdla/onnx.sh` (2 s) computes 35 networks (LeNet, one like MobileNet, one like ResNet and others, each in four ways of
onnxruntime's quantizer and with onnxsim's) on the host in the module's integers: no output is more than 2 steps from onnxruntime's, or 3 behind averages of 4 pixels, which are
often halves, and from onnxsim. That quantizes a tensor in front of a Relu as well, where onnxruntime rounds once more and the module does not:
on two of these networks the module's outputs are nearer to the float32 network's than onnxruntime's.

`tests/veryl/nvdla/quantize.py` quantizes a float32 network with [onnxsim](https://github.com/onnxsim/onnxsim) in the form the script takes.

A layer has one shift for all its multipliers and one for its biases, which is little where the kernels' scales are far apart, as in depthwise
layers. So the script computes the output's zero point in the bias with the rounded multiplier, which then cancels exactly, and gives the few
kernels whose biases would need a larger shift smaller weights and a larger multiplier. In MobileNetV2 the most that rounding can change of an
output went from 11 steps to 0.6.

The outputs of the layers share one piece of memory, `NET_BYTES`, in which a place is free again after the last layer that reads it.

The network above goes this way too, and its files are byte for byte what a script of its own made before. `ONNX=FILE` with `CNN=DIR` runs
another network of digits. The [model zoo](https://github.com/onnx/models)'s `mnist-12-int8.onnx` (5x5 convolutions of 8 and 16 kernels, two
maximum poolings, a matrix product) on the board: 39,288 cycles (0.82 ms) an image, 1000 images 20 times with all outputs what the host
computed. Over the 10000 test images 97.3 % of the outputs are onnxruntime's and the others off by 1. Plain C++ on the SoC's CPU takes
45,586,000 cycles.

| | Cycles | Computing | Products |
| --- | --- | --- | --- |
| 28x28x1, an image, 5x5 to 28x28x8 | 11,482 | 7,868 | 156,800 |
| maximum of 2x2 | 4,089 | 1,582 | 6,272 |
| 14x14x8, 5x5 to 14x14x16 | 21,304 | 19,614 | 627,200 |
| maximum of 3x3 | 1,812 | 590 | 2,304 |
| to 10 | 598 | 110 | 2,560 |

### ResNet-8

MLPerf Tiny's network for image classification, with its published weights (`tests/veryl/nvdla/resnet8.py` makes the ONNX file, quantized to
int8 by onnxsim): 14 layers, three of them sums, 12.6 million products, 110 KB of weights, so each layer's are copied when it starts. On the
board an image of CIFAR-10 takes 495,602 cycles, 10.3 ms at 48 MHz, with 4 kernels at a time; the SoC's CPU alone takes 368 million, 742 times as
many. 200 images 20 times gave what the host computed. In simulation 1 and 2 kernels take 1,751,000 and 910,000 cycles.

| 10000 test images | Right |
| --- | --- |
| float32, onnxruntime | 87.19 % |
| int8, onnxruntime | 87.21 % |
| int8, the module's integers on the host | 87.16 % |

The outputs are up to 5 steps from onnxruntime's. That is rounding which grows through the layers: with onnxruntime's own tensor as its input no
layer was off by more than 1 (looked at with another quantization of this network and of MobileNetV2). So `run.sh` takes `OFF=10` here, and the
accuracy says more.

### MobileNetV2

The model zoo's `mobilenetv2-12.onnx` for ImageNet, 224x224, quantized by onnxsim (`tests/veryl/nvdla/mobilenet.py`): 64 layers, 301 million
products, 4.4 MB of weights, 1.7 MB for the layers' outputs. An image takes 16,752,256 cycles on the board, 0.35 s, of which the module
computes in 14.4 million. 8 images 25 times gave what the host computed. It needs 2 or 4 kernels at a
time: with 1, the weights' memory is too small for 8 kernels of 1280 channels.

It copies 6.6 million words of 32 bits, at most one a cycle, in 6382 runs. What made it quicker:

| | Cycles |
| --- | --- |
| the first version | 22,026,177 |
| a layer whose weights all fit into the module at once goes strip by strip of its input through all its kernels, so the input is copied once and not for each part of the kernels; the firmware writes only the registers that change from a run to the next, from a list it makes once | 20,735,971 |
| the copies go on while the module computes, as above | 16,752,256 |
| the SDRAM's clock for 63 MHz, a cycle more for each read | 16,769,523 |
| 8 depthwise kernels a step | 14,535,067 |
| 8 kernels a step wherever a sum has 2 steps or more | 10,920,395 |
| for the first layer too; 16 KiB of input and 8 of output; an estimate with the runs' times in it ("Where the module waits") | 9,169,620 |
| a row of a depthwise kernel of 3x3 a step (`slide`) | 8,253,549 |
| the copier reads the runs' registers, and what is with it ("The CPU's reads of the SDRAM") | 7,596,090 |
| the input's memory is a ring | 7,487,802 |
| a layer begins in the one before | 7,461,650 |
| a 1x1 layer and the depthwise one behind it in turns | 7,078,468 |
| groups of kernels relieve one another | 6,902,276 |
| a depthwise layer and the 1x1 one behind it line by line | 6,805,187 |
| the last layer's weights of 4 bits | 6,640,037 |
| two lines of a depthwise layer at a time | 6,486,608 |
| an image's lines stay in the ring | 6,449,869 |

The last is 107.5 ms at the 60 MHz that `run.sh` asks for with 4 kernels at a time. Before `slide` the module computed in 7.2 million cycles,
of which the depthwise layers were 2.6; they are 1.1 now, and all layers 6.0, with the lines that pairs compute twice. 2.4 million words
are loaded and 0.8 stored, before the last layer's weights went from 0.32 to 0.16. 64 products in every cycle
would be 4.7 million. ResNet-8 takes 253,614 cycles, 4.2 ms, and the digit network 10,153, 0.17 ms.

The test images are 2825 of Imagenette's, ten easy classes of ImageNet, so this is no accuracy on ImageNet:

| Of 2825 images | Right |
| --- | --- |
| int8, onnxruntime | 78.76 % |
| int8, the module's integers on the host | 78.65 % |

onnxsim's calibration by the mean square error did best on 1000 other images: 776 right, 778 in float32, 765 with the zoo's own int8 file. Its
ranges by minimum and maximum gave 749. Its equalization of weights across layers leaves depthwise layers and Relu6 out, so it does nothing here.

Weights of 4 bits were tried for the layers of 1x1, when the module took 8 kernels a step only with them (10,144,226 cycles with all 35 of
them and 12,917,293 with the 9 that have 60,000 weights or more; that version is in the history of `quantize.py`). onnxsim's quantizer has 8
bits only, and its methods of rounding are not for convolutions. All layers of 1x1 with 4 bits had 77.13 % of the 2825 images right by
onnxruntime, 1.6 points less than with 8: 154 images were wrong that had been right, and 114 the other way round. The layers with few weights
are what it costs, and they are at the front, where the images are large and most of the time goes. The 9 large ones alone showed no loss
(79.36 %). On the 1000 other images, all layers of 1x1 with 4 bits:

| Rounding | Right of 1000 |
| --- | --- |
| to nearest, the scale with the least square error of the weights | 495 |
| the bias makes up for the mean of the change | 702 |
| GPTQ: the weights that are still to be rounded make up for the error of those before, by how the inputs go together | 763 |
| the scale with the least error of the output | 767 |
| (8 bits, onnxsim) | 776 |

onnxruntime's optimizations change how some layers round, for int8 by 19 of the 2825 images. The table of the 2825 is without them, that of the 1000 with.

## Not covered

- Of the convolution: dilation, Winograd, compressed weights, image input, deconvolution, batches, int16 and fp16, the input
  convertor (offset and scale). The driver does not split a layer's width or its channels: as many lines of the input as the kernel is high
  have to fit into the input's memory, and one kernel into the weights.
- Of the post-processing: bias or multiplier for each element, PReLU, tables, element-wise operations but the sum, the output's
  offset and scale.
- Pooling of the minimum, and averages that leave the padding out; normalization (CDP), reshaping (Rubik), the bridge DMA, the register interface (CSB) with its two sets of registers,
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
  overflow below 2**16 weights in a kernel, more than the memories here hold, so that saturation never happens and is left out.
- The order of the post-processing (bias, then multiplier, then truncation, then ReLU) is that of the batch normalization data
  format ("add", then "multiple with the result after addition"). Whether the sum of the bias saturates to 32 bits there is not said; here it does.
- The equation of the convolution pairs the width with `r` and the height with `s`, while the kernel is R high and S wide in the
  others. Here a kernel's width goes along the input's.

## What the generator lacks

- Registers inside long arithmetic. It puts them around multipliers and in sums only, so the first version, all of the
  post-processing in one step, was at 36 MHz. The source now carries values over to the next step by hand, for 5 more cycles.
- Shifts by a variable (written as five constant ones), calls (macros here) and the type `long long`.
- An index has to be widened to `int` once and used by all lanes; widened for each lane, the loop is silently no pipeline.
