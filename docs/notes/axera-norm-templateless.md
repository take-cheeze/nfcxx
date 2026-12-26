# RMSNorm, SiLU, Softmax, Add and Mul for the AX650 with no template (`tools/axera/norm_gen.py`)

`linear_gen.py` generates a linear layer from its weights and calibration. This generator does the same for work
of the main engine that sits between PLaMo's linear layers: `rms_model` (`y = x / sqrt(mean(x * x) + eps) * g`),
`split_model` (the same norm with one channel apart), `softmax_model` (last axis) and `flat_model` (`Add`, `Mul`,
`Silu`, and `Gate`: `silu(a) * b`). Activations are 16-bit. It reads no Pulsar2 output.

- Code: `tools/axera/norm_gen.py`, `tools/axera/norm_sweep.py` (native builds, card comparison, fixture).
- Tests (no Docker, no device): `tools/axera/tests/test_axera_norm_gen.py`, against
  `tools/axera/tests/data/norm_gen_natives.json.gz` (hashes of 98 native builds). They also run the generated
  queues on a small model of the engines in several engine orders.
- Everything was learned from native builds (Pulsar2 7.0-lite, AX650, MinMax) and runs on the card.

## Result

Range: 2 <= k <= 10240, 1 to 65536 rows, one or three cores.

| | native builds | queues and `npu_params` equal | output bits equal on the card |
| --- | --- | --- | --- |
| RMSNorm, Add, Mul | 46 | 21 | 46 |
| Softmax | 14 | 8 | 14 |
| SiLU, with the native build's table segments | 14 | 5 | 14 |
| SiLU times a tensor, same | 6 | 1 | 6 |
| Add, Mul on three cores | 4 | 0 | 4 |
| Split norm | 14 | 0 | 14 |

- "Output bits": native against generated, 3 random inputs per build. 5 of the first 60 builds use three cores.
- Builds that are not equal use the generator's own schedule (tiles by blocks of rows), or the same jobs with the
  PARAM jobs in another order.
- Random shapes and calibrations on the card, against a simulation of the job arithmetic: 49 norms (within 2.9
  weighted steps), 33 `Add` / `Mul` (within 2.3 steps), 141 softmaxes (under 3 output steps). The norm's steps are
  weighted by what one step of the variance or the root is worth in a row: a row much smaller than the largest one
  has few steps there, so the 16-bit norm itself is inexact (1363 x 5: up to 53 output steps from the float result).
- Speed is that of the native builds within the noise: norm 64 x 2560 on three cores 0.36-0.38 ms (native
  0.36-0.43), softmax 64 x 2048 on one core 0.36 ms (0.33-0.36), on three 0.31-0.32 ms (0.32-0.34).

The unit, strobe and delta rules of `linear_gen.py` hold for the main engine: no repeated write and no order
conflict in the small builds or in two whole PLaMo layers.

## Softmax

Two jobs per tensor: `exp` of the distance below the row's maximum, then the division by the row sum.

- The distance `(q - max q) * s_x` is rounded to 1/2048. This bounds the accuracy: over the random runs the error
  against the float softmax reached 9.3e-4 of the largest output. Native builds have the same error.
- `exp` comes from a table: nine segments of 16 steps, each with a start (11 fraction bits) and a scale (32 fraction
  bits), with linear interpolation. The table is the same in all 14 builds. It is copied from them; how Pulsar2
  chose its values is not known.
- The input is multiplied by `float32(1 / s_x)`, not divided by `s_x`. A simulation that divides rounds ties the
  other way, which shows as up to 30 output steps on about 1 element in 40,000.

## Split norm (`split_model`)

The two pre-norms of a PLaMo layer keep the one large channel apart: `a [R, k]` and `c [R, 1]` (k = 2559), with
`var = (sum(a * a) + c * c) / (k + 1) + eps`. Pulsar2 folds most of the graph into constants:

- One scaled add makes `(mean(a * a) * k + c * c) / (k + 1)`: its two multipliers are `s_mean * k / (k + 1) / s_ms` and
  `s_sqc / (k + 1) / s_ms`, 15 fraction bits. A second adds `eps`, as in the plain norm.
- The factor of `c` is a scalar and no job: `yc` has the codes of `c / rt` and only the output scale differs.
- `npu_params` (constants and multipliers) is equal in every native build whose IO offsets are also the same.

Random shapes, factors and calibrations on the card: 48 split norms within 2.4 weighted steps of the simulation.

**A trap.** A DEQUANT leaves two registers set that the next job must not inherit: the output mode (`0x7c0`, to
float) and `0x1b50`. The first version ran the divide of `c` right after one, so it stored floats: every output was
wrong, some runs failed, and the card stopped answering in the same minutes (the bad model may have caused that; it
is not proven). Every job now writes `0x7c0`, two-operand jobs and QUANT write `0x1b50`, and the tests' engine model checks both.

## SiLU

One table job on the main engine (`ctl 0x100101`, `0x1be0 = 0x88`), the form of the real PLaMo layer. Pulsar2 makes
it of a `Silu` node; a model of `Sigmoid` and `Mul` alone is not fused.

- The table has 16 segments of 16 intervals: a start (input code), a scale (`q`, 16 fraction bits, intervals per code)
  and 257 values with linear interpolation. Value `16 i + j` is `silu` at code `start_i + j * 65536 / q_i`; the last one is
  at code 65535.
- **The values follow from the calibration.** Computed in single precision as `x / (1 + exp(-x))`, `/ s_y + zp`,
  rounded, all 16,191 values of 63 tables (53 of them from builds of real PLaMo layers) are equal to Pulsar2's.
- **The segment starts do not.** Pulsar2 places them by a rule I did not find. The generator chooses its own: the
  segments with the smallest largest error that cover all codes (about 0.05 s). Over every input code of 63 tables
  the largest error is 1.5 output steps, against 21.6 with Pulsar2's segments, and never larger for the same table.
- So a generated SiLU does not have the native output bits. The comparisons in the table above put the native
  build's segments into the generator, which checks the job format.
- With the generator's own segments, the card gives exactly the codes of `simulate_table` on all 65,536 input codes
  of 14 calibrations (8 of real PLaMo layers: within 1.4 steps of the float result; 6 synthetic: within 5.0, the
  worst with nearly all of the input range below zero).
- Random elementwise ops on the card, one and three cores: 14 `Add`, 14 `Mul`, 19 `Silu`, 13 `Gate`, all within 3.9 steps of
  the float result.

## Not generated

- **MatMul of two activations.** Looked at in 6 builds only (`[R, K]` by `[K, 128]`, R 1 to 64, K 128 to 2048).
  Known: the main engine quantises both inputs, transposes and repacks `b`, and splits 16-bit codes into bytes; the
  matrix engines multiply the low and high bytes in separate passes and keep partial sums. At 64 x 512 a new
  calibration changes values in the main engine's queue and `npu_params`, and only three slot-table records
  elsewhere, so the matrix queues depend on the shape alone there. Not known: the tiling rule, the packing order for
  each shape, and the partial-sum addresses for more than one tile (2048 inputs take 35 jobs per matrix engine, 512
  take 9).
- The rest of the layer: rotary position, slices, concats and the cache.
- 8-bit activations.

## Fitted

The lane count of a constant shorter than 17 elements in the scaled add (`FITTED` in the code) fits 1 to 17, 32, 64,
128 and 512 elements; its meaning is not known.
