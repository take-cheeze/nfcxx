# A linear layer for the AX650 with no template (`tools/axera/linear_gen.py`)

Every emitter under `tools/axera` so far starts from a Pulsar2 build of the same shape and rewrites values in
it. `linear_gen.build_model(w, s_x, zp_x, s_y, zp_y)` writes the whole compiled model of
`y = MatMul(x [1, k], w [k, n])` from the weights and the calibration: the five engine queues, `npu_params`,
the MCode blob and the model wrapper. It reads no Pulsar2 output.

- Code: `tools/axera/linear_gen.py` (the generator), `tools/axera/linear_sweep.py` (native builds and the
  test fixture).
- Tests (no Docker, no device): `tools/axera/tests/test_axera_linear_gen.py`, against
  `tools/axera/tests/data/linear_gen_natives.json.gz` (hashes of 160 native builds, 87 KB).
- Everything was learned by comparing native builds (Pulsar2 7.0-lite, AX650, NPU1, MinMax) and by running
  generated models on the card. Nothing comes from Pulsar2's code.

## Result

Range: 577 <= k <= 16384 (checked up to 10240), any n; one row, 8-bit weights, NPU1.

| native builds | count | queues equal | equal but the delays | own schedule |
| --- | --- | --- | --- | --- |
| one input segment (k <= 1152), weights fit the region | 123 | 123 | | |
| several segments, weights fit | 27 | 5 | 14 | 8 |
| weights larger than the region (about 3.1 MB) | 10 | | | 10 |

- `npu_params`, the wrapper and the blob's fields equal Pulsar2's in all 160; 35 files are byte-identical.
- On an AX8850, 22 of these shapes were run against the native build of the same weights and calibration, four
  inputs each: every output is bit-identical. They cover every row of the table, up to 2560 x 10240 and
  10240 x 2560.
- Speed, generated against native (min of 20 runs, two rounds): 2560 x 10240 1.47-1.48 ms against
  1.47-1.48 ms; 10240 x 2560 1.42-1.44 ms against 1.43-1.46 ms.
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

## Weights larger than the region

The generator uses its own layout: `x` and a large `y` first, then a ring of slots, each for one chunk pair. A
copy engine that loads into a used slot waits for a signal its matrix engine gives after computing the slot's
last chunk. The tests run the waits, signals and launches of all five queues in a small simulator under four
engine orders and check that every weight load finds its own chunk and that nothing hangs; removing the waits
makes it fail.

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

- `k <= 576` uses other weight layouts (64-output tiles, plain bytes); not generated.
- One row, 8-bit weights, NPU1. The 32-row and 64-row PLaMo layers are fused graphs with a cache on three
  cores, not this program.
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
AXCL_LXD_VM=axcl-vm python tools/axera/linear_gen.py device 888,424 640,32 1120,2048
```
