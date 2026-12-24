# C++ to Veryl (high-level synthesis prototype)

Experimental. `scripts/pathb-veryl-emit.rb` turns one function of a Path B IR module into a Veryl state machine.

```
scripts/setup-pathb.sh && scripts/setup-veryl.rb   # once
scripts/pathb-dump.rb --ir dot.cpp > dot.ir
scripts/pathb-veryl-emit.rb --top=dot --depth=64 dot.ir > dot.veryl
tests/veryl/hls/run.sh                             # simulation against the host build (needs verilator)
```

## How it lowers

- The IR is put in SSA form by `scripts/pathb-ssa.rb`, which also promotes the scalar locals.
- Each operation is a wire, so dependent operations chain within a cycle. `phi` values and loaded data are registers;
  a load's wire is the RAM's output in the cycle it arrives and the register afterwards.
- A state lasts until it needs a RAM port a second time, data it has only just asked for, or a register that changes
  at the clock edge (a `phi` on the edge taken). Blocks that only jump cost nothing. Loads from different pointers can
  be issued in one cycle.
- A branch whose arms only compute (`&&`, `?:`) becomes muxes.
- An innermost loop whose body is one path, touching each memory at most once an iteration, is pipelined: one state,
  a new iteration every cycle, a valid bit for each later stage and delayed copies of the values they read. A load's
  data is one stage after its address. No order between iterations has to be kept, since each memory is used once.
  A loop stays unpipelined when an address or the loop condition depends on the previous iteration's load, when it
  branches or has an inner loop, or when a value other than a `phi` of its header is used after it. `--no-pipeline`
  turns this off.
- In a pipeline a product of two variables has registers before and after the multiplier, two more stages. An iteration
  still starts every cycle, but each entry to the loop costs two cycles more. `--mult-registers=1` leaves out the ones
  before, `0` both. A loop where the product feeds its own next iteration's operands gets none.
- A product with a constant is up to three shifted copies added or subtracted, if that is enough; else, as a product of two
  variables, a DSP block.
- An addition whose operands have no bit in common that may be 1 is an "or" (the steps of a binary search), `a <= b` is
  `!(b < a)`, one carry chain instead of two, and the end of a loop is tested on the counter before its addition.
- A pointer parameter `p` is a memory port (`o_p_addr`, `i_p_rdata`, `o_p_we`, `o_p_wdata`) on a synchronous RAM of
  `--depth` elements outside the module (`--depth=64,w=1024` gives `w` another size). An index outside it stops the module with `o_error`.
- `--unroll=N` writes out each innermost loop that always runs the same number of times, at most N (not the loops around
  it), and `--lanes=a=4` makes the port of `a` four elements wide, with a write enable for each. A pipelined loop can then
  touch up to four elements of `a` an iteration, if their indices differ by constants and they are in one row (elements
  4r to 4r+3). What cannot be decided when it is compiled is checked when it runs: a group that crosses rows raises `o_error`, although the
  C++ is valid. Stores have to fill the row. What one iteration adds to a running sum is added up as a tree first, with
  a register after every two additions. Both options are off by default.
- A pipelined loop that is all another loop does, between parts that only compute, is flattened into it: the nest is one
  pipeline and does not drain between the outer loop's iterations. What followed the inner loop is done in its last
  iteration; a load or store there happens only then, and it may not touch a memory the inner loop uses. Several loads from
  one memory there, such as a search, are in successive stages; the inner loop then has to run a known number of times.
  If it may run no times (`for (k = 0; k < i; k++)` when `i` starts at 0), or fewer times than those stages span, the loop
  has idle iterations: the inner condition guards what an iteration loads, stores and changes. A nest that does not come
  out as a pipeline is left as it was. `--no-flatten` turns this off.
- A scalar parameter is an input. `i_start` starts a call, `o_done` and `o_result` end it.

## The floor

The first line of the output says how many cycles a run takes at least: the generator runs the function's control flow
(`--assume=n=64` gives a scalar argument a value for this) and counts the accesses to each memory. A port serves one row a
cycle, so the memory with the most gives the floor. It is a floor for this way of scheduling: every load and store of the
program is an access, and no value is kept from one to the next. There is none if a branch depends on loaded data.

`tests/veryl/hls/run.sh` prints it next to the cycles and fails if `dot`, `fir`, `matmul`, `matvec`, `axpy`, `rank`,
`prefix` or `brief` is more than 16 cycles above its own. With the default options:

| Kernel | Floor | Cycles | Without flattening |
| --- | --- | --- | --- |
| `dot` | 64 | 70 | 70 |
| `fir` | 904 | 910 | 1290 |
| `matmul` | 512 | 518 | 914 |
| `matvec` (4 products a cycle) | 16 | 23 | 74 |
| `rank` (a sum, then a search of 6 loads) | 64 | 74 | 106 |
| `prefix` (the inner loop may not run) | 120 | 127 | 215 |
| `brief` (2 iterations, then a search of 6 loads) | 192 | 202 | 386 |
| `rowsum` (stores to the memory it reads) | 64 | 90 | 90 |
| `mix` (prefix sum in place) | 820 | 1021 | 1021 |

What is left: a nest that reads and writes one memory (`rowsum`, `mix`). The floor counts the busiest memory only, so it
is low for loops that run one after the other on different memories: the layers of an ONNX model are such, and the
classifier's floor with 8 products a cycle is really 3136 for the first layer and 40 for the second.

## Accepted subset

Integer and `bool` values, `+ - *`, shifts by a constant, bit operations, comparisons, conversions, loops and branches, and loads and stores
indexed from a pointer parameter. Everything else is refused with exit 3, among them: calls, division, shifts by a variable,
`switch`, local arrays, globals, pointer arithmetic other than indexing and floating point.

## Measured

`tests/veryl/hls`, `--depth=64`. Cycles are from Verilator (`clip` and `pipe` depend on the data: the last trial).
"Unpipelined" is `--no-pipeline`. Cells are from Yosys `synth_gowin` `stat` of the pipelined module alone. MHz is from
`nextpnr` with a block RAM on each port, in a throwaway harness that is not in the repository. All of it is with
`--mult-registers=0 --no-flatten`; flattened, `fir` takes 908 cycles and `matmul` 516 (cells and MHz were not measured
again).

| Kernel | Cycles unpipelined | Cycles | Flip-flops | LUTs | ALU | MULT18X18 | MHz |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `dot` (64 pairs) | 130 | 68 | 103 | 115 | 90 | 1 | 170 |
| `fir` (16 taps, 904 multiply-adds) | 1938 | 1162 | 104 | 210 | 258 | 1 | 147 |
| `matmul` (8x8, 512 multiply-adds) | 1170 | 786 | 137 | 271 | 380 | 1 | 164 |
| `mix` (first loop pipelined, prefix sum not) | 1146 | 1021 | 302 | 372 | 327 | 0 | 179 |
| `clip` (branches: not pipelined) | 318 | 318 | 233 | 815 | 211 | 0 | 101 |
| `pipe` (hazard test) | 95 | 36 | 200 | 445 | 221 | 2 | 152 |

These MHz are too high: nextpnr left out the paths through small LUTs and multipliers (see the measured ones below).
The hold-time violations `nextpnr` reports with 32-bit block RAMs are false
([veryl-fpga.md](veryl-fpga.md)).

The first version, one operation a state, took 773 cycles for `dot`, 1100 for `clip` and 3831 for `mix`.

Yosys maps `dot`'s 32-bit multiply of two sign-extended `int16_t` to one 18-bit multiplier without help.

## On the Tang Nano 20K

`scripts/veryl-board.rb KERNEL.veryl OUTDIR` writes a top level with a block RAM on each memory port and a UART (1 Mbaud)
in front of them: the host fills the RAMs and the scalar inputs, starts the kernel and reads back the status, the cycle
count, the result and the RAMs. The commands are in the script's header, a C++ host side is `tests/veryl/board/link.h`.

```
tests/veryl/board/run.sh                      # the same top level in Verilator, down to the UART pins
TTY=/dev/ttyUSB1 tests/veryl/board/run.sh     # on the board, loaded into SRAM (about 1 min)
```

On a board all six kernels equal the host's results in 200 random trials each, `dot` with a memory that is too small
raises `o_error`, and a 1x64x16 ONNX layer equals onnxruntime in 100 trials. The cycle counts are those of the simulation.

`MHZ=N` runs the board, and `--mhz=N` of `veryl-board.rb` the top level, from the PLL. All of the above also passes at
81 MHz. The highest clock at which 60 trials were right, on one board at room temperature, in steps of 9 MHz with only
the PLL's dividers changed between them, against nextpnr's estimate for the same placement:

| Kernel | Multipliers | nextpnr MHz | Highest right MHz |
| --- | --- | --- | --- |
| `clip` | 0 | 81 | 99 |
| `mix` | 0 | 92 | 135 |
| `pipe` | 2 | 96 | 126 |
| `dot` | 1 | 118 | 99 |
| `fir` | 1 | 93 | 90 |
| `matmul` | 1 | 98 | 90 |

With small LUTs untimed the estimates were 105 to 186 MHz.

These were measured without registers around the multiplier. With them (144 MHz was the highest tried):

| Kernel | Registers | Cycles | Highest right MHz | Time |
| --- | --- | --- | --- | --- |
| `dot` | 0, 1, 2 | 68, 69, 70 | 99, 108, 144 | 0.69, 0.64, 0.49 us |
| `fir` | 0, 1, 2 | 1162, 1226, 1290 | 90, 108, 135 | 12.9, 11.4, 9.6 us |
| `matmul` | 0, 1, 2 | 786, 850, 914 | 90, 117, 144 | 8.7, 7.3, 6.3 us |

## Not done

- Outside a pipelined loop a multiplier is still chained with what is before and after it in one cycle. The registers
  around it are flip-flops of the fabric, not the ones inside the DSP block.
- Each entry to a pipelined loop fills and drains it, so short inner loops gain less. Outer loops are not flattened.
- Several accesses to a memory an iteration only within a row of `--lanes`, no partial unrolling, no bit-width narrowing or resource sharing.
  No limit on the logic chained into one cycle.
- An out-of-range index stops a pipeline with `o_error`; what earlier iterations still had in flight is not stored.

## ONNX input

`scripts/onnx-veryl.rb MODEL.onnx OUTDIR` takes a chain of int8 `QLinearMatMul`, each with an optional `Relu`, writes it
as one C++ function with a loop nest for each layer, and lowers that as above into one state machine. Anything else is
refused. It does not go through `lib/uop`.

The float32 requantization has no hardware multiplier. Its result only rises with the sum, so the generator finds, by
float32 arithmetic, the smallest sum for each of the 256 outputs, and the kernel searches that table (the RAM port `t`)
in 8 steps. An exact integer multiply and shift is not the same: at a scale of 0.02 * 0.01 / 0.5 the sum -318750 gives
-127 exactly and -128 in float32, which is what onnxruntime returns.

The ports are RAMs: `x` (the input, int8), `y` (the output), and for layer i `w<i>` (int8 weights), `t<i>` (256 int32)
and, between two layers, `h<i>` (int8). The weights and tables are not built into the hardware; whoever drives the
module loads them.

`tests/veryl/onnx/run.sh` compares models of one to three layers with onnxruntime (it needs the `onnx`, `onnxruntime`
and `numpy` Python packages; `PYTHON=` names the interpreter):

| layers | cycles |
| --- | --- |
| 64 to 16 | 1038 |
| 64 to 32 to 10 | 2395 |
| 784 to 32 to 10 | 25435 |

The last has the sizes of a digit classifier but random weights. With every RAM in block RAM (and a harness that only
loads them) it takes 17 of the Tang Nano 20K's 46 block RAMs, 3 multipliers and about 2100 LUT4, and places and routes
at 112 MHz (measured before the loops were flattened), so 25435 cycles would be about 1 ms at the board's 27 MHz. The tool also reports hold-time violations; the
ten worst, which are all it lists, start at the harness's load register.

`--lanes=2|4|8` computes that many products a cycle. `x`, `w<i>` and `h<i>` are then that many elements wide, the inputs of every
layer have to be a multiple, and `weights<i>.bin` has one output's weights after another. On the board, 100 inputs each equal
to onnxruntime:

| Layers | Products a cycle | Cycles | MHz | Time |
| --- | --- | --- | --- | --- |
| 64 to 16 | 1 | 1038 | 72 | 14.4 us |
| 64 to 16 | 8 | 144 | 72 | 2.0 us |
| 784 to 32 to 10 | 1 | 25435 | 72 | 353 us |
| 784 to 32 to 10 | 4 | 6381 | 72 | 88.6 us |

The floors of the first two are 1024 and 128 cycles. The search of an output now runs under the products of the next one;
before, the 64 to 16 layer took 1396 and 532 cycles at 81 MHz. Flattened, the models miss 81 MHz in nextpnr's estimate
(79.8 to 80.7 for the layer), so these ran at 72. In simulation the last model takes 3355 cycles with 8: its second layer
has 4 iterations of 8 inputs for 8 search steps, and is not flattened.

`tests/veryl/onnx/mnist_model.py` trains such a model (784 to 32 to 10, no biases, a few seconds in numpy) on MNIST and
quantizes it to int8; `MNIST=DIR tests/veryl/board/run.sh` runs it. It gets 9698 of the 10000 test images right in float32
and 9696 in int8. On the board at 72 MHz, all 10000 give what onnxruntime gives, so 9696 are right:

| Products a cycle | Cycles | Time an image |
| --- | --- | --- |
| 1 | 25435 | 353 us |
| 4 | 6381 | 88.6 us |
| 8 | 3355 | 46.6 us |

With idle iterations the second layer is flattened too, and 8 take 3247 cycles. All 10000 images give onnxruntime's output
at 72 MHz (45.1 us). At 81 MHz it stopped answering
within the first few hundred images, in three runs of three with `veryl-build.rb`'s placement (nextpnr's default seed), and
passed with `--seed 2`. The address arithmetic multiplied by a constant (`j * 784`) in DSP blocks, between a counter and a
block RAM's address in one cycle, and nextpnr 0.11.1 has no timing for those. With multiplier delays added to nextpnr that
design was at 71.7 MHz. The generator now writes a product with a constant as up to three shifted copies added or subtracted:
79.5 MHz in the same estimate, 4 DSP blocks fewer, and two runs of all 10000 images at 81 MHz with the default seed were right
(40.1 us an image). One placement was tried on the board. The kernel before idle iterations passed all 10000 at 81 MHz (3355 cycles, 41.4 us).

The time is the kernel's alone. 10000 images took about 5 minutes, with the build, nearly all of it the UART.
(1 and 4 were run on 200 images each, 196 right.)

### The reset

The harness's reset is synchronous. With Veryl's default, asynchronous one, the reset is each flip-flop's CLEAR, and nextpnr
timed paths that go in at CLEAR and out at Q, which only matter while the reset is held. nextpnr's estimates, asynchronous to
synchronous: `dot` 103 to 139 MHz, `matmul` 92 to 136, `fir` 93 to 117, the classifier with 8 products a cycle 76 to 84.
Every kernel here passed on the board at 81 MHz with it, the ONNX models and the classifier too (100 to 200 inputs each, the
classifier with 8 products a cycle all 10000; but see its placement note above). `dot`, `mix`, `fir`, `matmul` and `pipe` also pass at 99 MHz. The MHz in the tables above
are from before. LiteX's build still has the asynchronous one.

### The longest path of the ONNX models

It is a step of the search: the table's block RAM (2.3 ns), a 32-bit comparison and the next address, in one cycle. With the
three rewrites above (or, one carry chain, loop end), the MHz that nextpnr with multiplier delays gives the classifier for
seeds 1 to 3:

| Products a cycle | Before | After |
| --- | --- | --- |
| 8 | 79.5, 74.1, 81.4 | 87.6, 87.4, 88.1 |
| 1 | 87.4 (seed 1 only) | 92.2, 97.7, 99.4 |

"After" was placed for 99 MHz and "before" for 81.
On the board all kernels pass at 81 MHz, the one with 8 products a cycle on all 10000 images, and the one with 1 passes at
99 MHz (1000 images, 257 us each).

## Aliasing

Each pointer parameter has its own RAM, so two arguments that point into the same array in C++ do not behave the same here.
