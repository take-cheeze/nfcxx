# RMSNorm, Softmax, Add and Mul for the AX650 with no template (`tools/axera/norm_gen.py`)

`linear_gen.py` generates a linear layer from its weights and calibration. This generator does the same for work
of the main engine that sits between PLaMo's linear layers: `rms_model` (`y = x / sqrt(mean(x * x) + eps) * g`),
`softmax_model` (last axis) and `binary_model` (`Add`, `Mul`). Activations are 16-bit. It reads no Pulsar2 output.

- Code: `tools/axera/norm_gen.py`, `tools/axera/norm_sweep.py` (native builds, card comparison, fixture).
- Tests (no Docker, no device): `tools/axera/tests/test_axera_norm_gen.py`, against
  `tools/axera/tests/data/norm_gen_natives.json.gz` (hashes of 60 native builds). They also run the generated
  queues on a small model of the engines in several engine orders.
- Everything was learned from native builds (Pulsar2 7.0-lite, AX650, MinMax) and runs on the card.

## Result

Range: 2 <= k <= 10240, 1 to 65536 rows, one or three cores (`Add` and `Mul`: one core).

| | native builds | queues and `npu_params` equal | output bits equal on the card |
| --- | --- | --- | --- |
| RMSNorm, Add, Mul | 46 | 21 | 46 |
| Softmax | 14 | 8 | 14 |

- "Output bits": native against generated, 3 random inputs per build. 5 of the 60 builds use three cores.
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

## Not generated

- **The two pre-norms of a PLaMo layer.** They use a split form (`hidden_m [R, 2559]` and `hidden_c [R, 1]`).
- **MatMul of two activations.** Looked at in 6 builds only (`[R, K]` by `[K, 128]`, R 1 to 64, K 128 to 2048).
  Known: the main engine quantises both inputs, transposes and repacks `b`, and splits 16-bit codes into bytes; the
  matrix engines multiply the low and high bytes in separate passes and keep partial sums. At 64 x 512 a new
  calibration changes values in the main engine's queue and `npu_params`, and only three slot-table records
  elsewhere, so the matrix queues depend on the shape alone there. Not known: the tiling rule, the packing order for
  each shape, and the partial-sum addresses for more than one tile (2048 inputs take 35 jobs per matrix engine, 512
  take 9).
- The rest of the layer: rotary position, SiLU, slices, concats and the cache.
- `Add` and `Mul` on three cores, and 8-bit activations.

## Fitted

The lane count of a constant shorter than 17 elements in the scaled add (`FITTED` in the code) fits 1 to 17, 32, 64,
128 and 512 elements; its meaning is not known.
