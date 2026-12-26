# A linear layer for the AX650 with no template (`tools/axera/linear_gen.py`)

Every emitter under `tools/axera` so far starts from a Pulsar2 build of the same shape and rewrites values in
it. `linear_gen.build_model(w, s_x, zp_x, s_y, zp_y)` writes the whole compiled model of
`y = MatMul(x [rows, k], w [k, n])` from the weights and the calibration: the five engine queues, `npu_params`,
the MCode blob and the model wrapper. It reads no Pulsar2 output.

- Code: `tools/axera/linear_gen.py` (the generator), `tools/axera/linear_sweep.py` (native builds and the
  test fixture).
- Tests (no Docker, no device): `tools/axera/tests/test_axera_linear_gen.py`, against
  `tools/axera/tests/data/linear_gen_natives.json.gz` (hashes of 242 native builds, 46 of them with 16-bit activations).
- Everything was learned by comparing native builds (Pulsar2 7.0-lite, AX650, NPU1, MinMax) and by running
  generated models on the card. Nothing comes from Pulsar2's code.

## Result

Range: 577 <= k <= 16384 (checked up to 10240), n up to 262144 (checked up to 10240 on the card), 1 to 128 rows,
8-bit weights, 8-bit `x` and `y`, one core (NPU1) or three (NPU3). With 16-bit `x` and `y` (`bits=16`) `k` starts at 1;
see "16-bit activations". This section is about 8 bits.

| native builds, one core | rows | count | queues equal | equal but the delays | own schedule |
| --- | --- | --- | --- | --- | --- |
| one input segment (k <= 1152), weights fit the region | 1 | 123 | 123 | | |
| | 2-128 | 13 | 12 | | 1 |
| several segments, weights fit | 1 | 27 | 5 | 14 | 8 |
| | 12-128 | 4 | 1 | 1 | 2 |
| weights larger than the region (about 3.1 MB) | 1 | 11 | | | 11 |
| | 32-128 | 7 | | | 7 |

- Three cores: 11 native builds, the generator always uses its own schedule.
- The weight table equals Pulsar2's in all 196; 40 files are byte-identical.
- On an AX8850, 51 of these shapes (40 on one core, 11 on three) were run against the native build of the same
  weights and calibration, two or four inputs each: every output is bit-identical.
- 60 random shapes (widths up to 10240, 1 to 128 rows, one or three cores; `linear_gen.py random 30 1` and
  `random 30 2`) are all within 2.5 output steps of the float product; 12 more (`random 12 7 8`) are within 0.51 steps of the product of the
  rounded values.
- Speed, generated against native (min of 10 or 20 runs, two rounds), PLaMo's MLP sizes:

| cores | rows x k x n | generated ms | native ms |
| --- | --- | --- | --- |
| 1 | 1 x 2560 x 10240 | 1.47-1.48 | 1.47-1.48 |
| 1 | 64 x 2560 x 10240 | 2.28-2.30 | 2.28-2.29 |
| 1 | 64 x 10240 x 2560 | 2.31-2.38 | 2.33-2.34 |
| 1 | 128 x 10240 x 2560 | 3.57-3.58 | 3.66-3.68 |
| 3 | 1 x 2560 x 10240 | 1.42-1.43 | 1.41-1.44 |
| 3 | 64 x 2560 x 10240 | 1.60-1.61 | 1.63-1.69 |
| 3 | 64 x 10240 x 2560 | 1.55-1.56 | 1.53-1.55 |

- Six generated shapes without a native build are within 0.9% to 1.3% rms of the float product on the card.

The one-segment files that are not byte-identical decode to the same records. They differ in LZ77 choices of
the compressed queues and in the order of queue 0's four final waits, which also differs between native builds
of one model (`slot_table` in `build_model` sets it).

How the one-segment rules held up on shapes they were not written from:

| round | new shapes | equal as generated | what the misses showed |
| --- | --- | --- | --- |
| 1 | 15 | 6 | `k` not a multiple of 64 (fields follow the 72-input row blocks, `k` is rounded up to 32), odd chunk counts, a layer too large for the region |
| 2 | 14 | 9 | `k` not a multiple of 8 (one stride field), a single chunk, `n` not a multiple of 32 |
| 3 | 11 | 8 | a large `y` is rounded up to 32 bytes; `k` a multiple of 72 |
| 4 | 7 | 7 | |

The rules were first written from 65 builds with `k` and `n` multiples of 64. The shapes of rounds 1 to 3 are
no longer held out: the rules were corrected on them.

## The format, as far as this layer needs it

A queue is a list of 8-byte register records (`a1` write, `a8` write of a slot number, `a2` signal or wait,
`a3`/`a9` around a launch, `a4` delay, `a7` head). Three rules describe all 172 native linear builds
(`k` from 64 to 3072) without exception:

1. Registers come in units. A unit's registers are written in a fixed order, and the unit ends with a write
   to the engine's strobe register (`0x220` on the matrix engines, `0x150` on the main engine and copy
   engine 4, `0x4b0` on copy engine 3).
2. Inside a unit a register is written only when its value differs from what the queue last wrote to it.
3. `a8` records are always written.

So a generator only has to state, per job, the full value of every register of its units; the encoding
follows. The first job of a kind is long and later ones are short for this reason alone.

## The layer

The outputs are cut into chunks of 32. A chunk is `G` bytes of `npu_params`: 16 weight rows, then a 256-byte
requantization block (`linear_emit.wide_layout`).

| engine | queue | work |
| --- | --- | --- |
| copy 4, copy 3 | 4, 3 | load chunks from `npu_params` into the weight region |
| matrix 1, matrix 0 | 1, 0 | per chunk: load its requantization block, load its weight rows, compute 32 outputs |
| main | 2 | PARAM, QUANT (`x` to 8 bits), PARAM, DEQUANT |

- **Split:** with an even chunk count copy engine 4 takes the first half and 3 the second; with an odd count
  they alternate. Matrix engine 1 computes what copy engine 4 loads, matrix engine 0 what 3 loads.
- **Pipelining:** the compute of a chunk is staged, then launched together with the weight load of the next
  chunk (launch code `0x3000000`); the last compute is launched alone.
- **Memory:** buffers of at most 1024 bytes are bump-allocated in the scratch window at `0x2f7000`. A larger
  `x` or `y` goes into the weight region below it: `x` first, then chunk 0, then `y`, then the other chunks
  in load order.
- **Padding:** the matrix engines work on `k` rounded up to 32 inputs; padded inputs and the outputs that
  fill the last chunk have zero weights (code 128) and a zero requantization entry.
- **Sync:** a matrix engine waits for the copy engine's signal of each chunk and for the main engine's QUANT;
  DEQUANT waits for both matrix engines and both copy engines.

## Several input segments

Inputs are cut into segments of 1120, the remainder first (`linear_emit.wide_segments`). A chunk with 1152 padded
inputs stays one segment (native builds at 1130, 1150 and 1152); the split starts at 1184. Per chunk the first
segment's compute leaves 32 sums (128 bytes) in a scratch buffer, the later ones add to them, the last one
writes the outputs.

Pulsar2 orders these jobs by a cycle model: often chunk by chunk, for some shapes the first segments of many
chunks ahead of the rest (1280 x 768). The generator always goes chunk by chunk.

## Several rows

A matrix job computes 32 outputs for all rows at once, so the number of jobs does not depend on the rows. The size
fields grow with the rows, the row strides of `x`, `y` and the sums are set, and a chunk's sums take 128 bytes a row.

`x` or `y` of more than 65536 elements is converted in four jobs. Their byte offsets follow the weights in
`npu_params`, one PARAM job loads them, and conversion `j` reads word `j`. Rows whose width is not a multiple of 32
are padded in the 8-bit buffer and converted row by row. Pulsar2 uses 8 or 16 jobs for the largest tensors and
copies a split `y` once more inside the memory; the generator does neither.

## Weights larger than the region

The generator uses its own layout: `x` and a large `y` first, then a ring of slots, each for one chunk pair. A
copy engine that loads into a used slot waits for a signal its matrix engine gives after computing the slot's
last chunk. The tests run the waits, signals and launches of all five queues in a small simulator under four
engine orders and check that every weight load finds its own chunk and that nothing hangs; removing the waits
makes it fail.

## Three cores

An NPU3 program has 15 queues: six matrix, three main, three copy engines of one kind and three of the other. The
memory is 11.5 MB (scratch window at `0xaf7000`) and shared, and any engine can wait for a signal of any other. The
register blocks are those of one core.

In the native builds two copy engines load all the weights, for six matrix engines. The generator does the same:
chunk `c` is loaded by copy engine `c % 2` and computed by matrix engine `c % 6`, always with the ring of slots. A
chunk is computed when its engine loads the next one, so the ring must hold at least one chunk more per copy engine
than the three matrix engines it feeds. `x` and `y` are converted in three jobs, one per core.

One row gains little from three cores (1.42 ms against 1.47 for 2560 x 10240): reading the weights sets the time.

## 16-bit activations

`build_model(..., bits=16)` is Pulsar2's `U16` linear layer: 8-bit weights, 16-bit `x` and `y`. PLaMo's layers use it.
The program is the same; the differences:

- A 72-byte block of a weight row holds 36 inputs, not 72, and the segments are 544 inputs, the first one at most 576
  (`linear_emit.u16_segments`). Size and stride fields count bytes.
- Widths are padded to 16 values (32 bytes), not 32.
- **Short last chunk:** if the last chunk needs 16 outputs or fewer, it has 16: half the weight bytes, half the
  requantization block, and every field that depends on 32 outputs changes. A full chunk there stops the card
  (1 x 777 x 100).
- The compute of the first segment is never launched alone.
- A tensor over 32768 elements (64 KB) is converted in four jobs; one run may still have 65536 elements.

Of the 46 native builds the queues of 18 are equal, of 9 equal but the delays, 19 have another schedule (in the
three builds with 64, 100 and 288 inputs Pulsar2 uses another weight layout; the generator's works there too). The weight
tables of the other 43 are equal.

On the card 34 of these shapes (30 on one core, 4 on three) were run against the native build, four inputs each: every
output is bit-identical. 34 random shapes (`random 14 5 16`, `random 20 6 16`) are within 0.7 output steps of the exact
product of the rounded values. Speed, generated against native (min of 40 runs, two rounds):

| cores | rows x k x n | generated ms | native ms |
| --- | --- | --- | --- |
| 1 | 1 x 2560 x 10240 | 1.44-1.47 | 1.50 |
| 1 | 64 x 2560 x 10240 | 3.56-3.69 | 3.70-3.76 |
| 1 | 64 x 10240 x 2560 | 3.61-3.69 | 3.59-3.61 |
| 3 | 64 x 2560 x 10240 | 1.62-1.67 | 1.81 |
| 3 | 64 x 10240 x 2560 | 1.65-1.68 | 1.79-1.94 |

**A wrong rule in `linear_emit.py`:** `u16_segments` cut `ceil(pairs / 288)` segments. That gives a first segment of
more than 288 pairs at some widths, such as 1696, 3376, 5696, 6144 and 9728, and the card stops on it. The number is
`1 + ceil((pairs - 288) / 272)`. Native builds at 1696, 3376, 6144 and 9728 have exactly the tables of the corrected rule.
This is why 6144 and 9728 had been noted as widths whose table is "absent".

## A rule that fitted every build and was wrong

One mode bit of the matrix job was first read as "one row, or a padded last chunk". That agreed with all 24 multi-row
builds at hand and gave 18 bit-identical runs, but 2 x 900 x 330 made the card stop the run. The bit follows the
parity of the rows: the builds with padded outputs had 3, 5 and 7 rows. `linear_gen.py random COUNT SEED` was added
after this; it draws shapes nobody picked.

The 16-bit builds then showed what the bit is: it is set when the outputs of all rows are not a multiple of 64 bytes.
With 8 bits a chunk is 32 bytes a row, hence the parity. With 16 bits only the short chunk can set it.

`random` compares with the product of the rounded input and weights, not the float one. At 16 bits the weights' rounding
alone moves the output by hundreds of steps, which would hide errors.

## What is fitted, not derived

- The two `a4` delays in the matrix queues: `4 * rows - 55` before the weight load of chunk 1 (no record
  when it is not positive) and `4 * rows - 19` before later ones, with `rows = ceil(K / 72)`. They look like
  the compiler's cycle model; they were fitted on 9 to 16 rows.
- Which chunks each copy engine takes when the count is odd.
- The constants of each unit that no build varies. Most registers are of this kind; what they mean is not
  known.

- The delays do not change the result in the one case tried: a 1024 x 1024 layer gives the same output bits on
  the card with the fitted delays, without any and with 400. The generator writes none for several segments.

## Limits

- With 8-bit activations `k <= 576` uses other weight layouts (64-output tiles, plain bytes); not generated.
- 8-bit weights only. A whole PLaMo layer is a fused graph (norms, attention, a cache), not this program.
- `x` and `y` must fit the memory: 128 x 10240 x 2560 at 16 bits does not on one core and is refused.
- Other calibrations than MinMax over uniform weights were not built; the calibration only enters as four
  numbers (two lanes, two zero points) and the requantization table.
- No shape above 10240 inputs or 10240 outputs was run on the card.

## Reproduce

```
# native builds (about 25 s each, four at a time), then the fixture
python tools/axera/linear_sweep.py build ROOT 768,192 1024,2048 777,100,1,1
python tools/axera/linear_sweep.py fixture ROOT tools/axera/tests/data/linear_gen_natives.json.gz

# native against generated on the card, output bits
AXCL_LXD_VM=axcl-vm python tools/axera/linear_sweep.py device ROOT 768,192 1024,2048

# generated layers on the card against the float product
AXCL_LXD_VM=axcl-vm python tools/axera/linear_gen.py device 888,424 640,32 2560,10240,64,3
AXCL_LXD_VM=axcl-vm python tools/axera/linear_gen.py random 30 1
AXCL_LXD_VM=axcl-vm python tools/axera/linear_gen.py random 14 5 16   # 16-bit activations
```
