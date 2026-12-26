# MatMul of two activations for the AX650 with no template (`tools/axera/matmul_gen.py`)

Attention multiplies two run-time tensors twice: queries by keys and weights by values.
`matmul_gen.py` writes the whole compiled model of `y = a @ b` (`a [R, K]`, `b [K, N]`,
16-bit activations, one or three cores) from the shape and the calibration.

- Code: `tools/axera/matmul_gen.py`; native builds and comparison: `tools/axera/norm_sweep.py`
  (op `matmul<N>`).
- Tests (no Docker, no device): `tools/axera/tests/test_axera_matmul_gen.py`. They execute the
  queues on a model of the engines, check that every pair of conflicting memory accesses is
  ordered by signals, and compare the matrix engines' registers with 24 native builds.
- The blob, the queue format and the norm jobs: `docs/notes/axera-norm-templateless.md`,
  `docs/notes/axera-linear-templateless.md`.

## How the product is computed

The matrix engines take 16-bit inputs but only 8-bit weights, here loaded from memory that the
program itself wrote.

1. QUANT `a` and `b` to signed 16-bit codes, zero point 0. `y` is unsigned with a zero point.
2. Transpose `b` to `[N, K]` (copy engine 3).
3. Split it into bytes on the main engine: `high = b >> 8` (signed), `low = b - 256 * high`
   (unsigned), each a plane of `N` rows of `K` bytes.
4. Per segment of `K` (at most 576 inputs), a pass with the low plane and one with the high
   plane. Each adds to 32-bit sums, the last one writes `y`.
5. DEQUANT `y`.

`npu_params` holds only the requantization: per plane, one bias (the zero point of `y`) and one
multiplier per output, `s_a * s_b / s_y`, times 256 for the high plane. Every pass loads its
own multipliers. Raw sums of long rows would not fit 32 bits, so the sums are kept scaled;
their exact format is not known.

## Rules of the weight load

- A plane is cut into runs of 36 bytes, 16 rows to a group. With one group the loop over the
  runs is the innermost, otherwise the loop over pairs of groups.
- **Groups times runs may not exceed 32.** A job with 4 groups of 16 runs fails on the card. The
  24 native builds never go above 32, and use up to 16 groups (256 outputs).
- Registers `0x300`-`0x330` hold the end of the plane in 32-byte units, and its negative.
- The registers of the multiplication are those of the 16-bit linear layer, with the number of
  groups where that one has whole and half chunks.

## What is the generator's own

Pulsar2 picks the engine for the transpose, the tiles and the addresses by rules that are not
derived here, so the programs are not byte-identical. The generator takes tiles of up to 256
columns, shares each between the two matrix engines, and prepares a tile while the other one is
multiplied (without this, 64 x 64 by 64 x 2048 took 0.47 ms, now 0.38).

On three cores each core takes its own columns of `b`, with its own engines and buffers. The codes
of `a` are shared: each core converts some of the rows and waits for the others before it multiplies.

## Checks on the AX8850

- 24 native one-core builds (R 1-64, K 16-2048, N 16-2048) and 6 three-core ones: output bits equal
  on three inputs each.
- 90 random products (R 1-128, K 16-2240, N 1-1784) and 6 at the limits (K up to 8192, N 2048):
  at most one output step from the product of the rounded inputs. 40 more on three cores: the same.
- Speed: the same as Pulsar2 within the noise of about 0.03 ms. The products of a PLaMo layer:

| product | Pulsar2 | generated |
| --- | --- | --- |
| 64 x 64 by 64 x 2048 | 0.388 ms | 0.381 ms |
| 64 x 2048 by 2048 x 64 | 0.378 ms | 0.400 ms |

These times include moving the float32 inputs and outputs, which a joined program does not do.

What three cores gain (minimum of three rounds; the smallest product takes 0.26 ms, which is the
cost of the call itself):

| product | one core | three cores |
| --- | --- | --- |
| 64 x 64 by 64 x 2048 | 0.36 ms | 0.32 ms |
| 128 x 576 by 576 x 2048 | 0.99 ms | 0.64 ms |
| 128 x 1024 by 1024 x 1024 | 0.89 ms | 0.71 ms |
| 128 x 2048 by 2048 x 512 | 0.91 ms | 0.79 ms |

## A trap: a dead card

When the card dies, the first sign is wrong output from every model, native ones included; the
errors come minutes later. The guest's `dmesg` then says `device 3: dead!` (not `device dead`).
Compare the number of such lines before and after each run, and run a native control model
before believing that a generated program is wrong. `tools/axera/vm/README.md` has the reload.

## Not done

Batches (heads), a `K` that is not a multiple of 16, 8-bit activations.
