# AX650 / AX8850: joining generated operations into one program

`tools/axera/program_gen.py` puts several generated operations into one program, with no
template. Between operations the data stays in on-chip memory as 16-bit codes, so only the
first and last steps move float32 tensors, and the card is called once. There are three programs,
each for one or three cores:

- `attention`: `softmax(q @ k.T * scale) @ v` for any number of heads.
- `mlp`: norm, linear, SiLU, gate, linear, norm and the residual.
- `decoder_attention`: the attention half of a decoder layer. Norm, `qkv` projection, norms of q and k,
  rotary position, cache with grouped heads, mask, softmax, output projection, norm, residual.

## How it works

- `Program` holds one core's queues and memory. Its operations (`load`, `linear`, `rms`, `softmax`, ...)
  take and return `Codes` (address, shape, grid, how the codes are stored).
- `matmul` is `split` (the main engine makes byte planes of `b`) and `multiply` (the matrix engines). A
  product is still being computed when `multiply` returns. The next operation waits for it, except
  a `load`, `fetch` or `split` on other memory: `v` is split while `q @ k.T` is computed.
- Every core runs the same program. Private tensors lie in the core's third of the memory. Shared ones
  (`shared=True`) are computed by all cores together, and `meet` is the barrier before a core reads
  what another one wrote. `own` and `share_again` switch between the two.
- `fetch` and `emit` move inputs and outputs of 16-bit codes (`build(u16=...)`) with copy engine 4 alone.
  The key/value cache uses them: half the bytes of float32, and no work for the main engine.
- Weights go through a ring at the top of each core's memory while the previous chunk is multiplied.
- `into=` uses the memory of codes that are no longer needed.

## What the hardware needs

- **A job inherits registers.** The Softmax never writes `0x1b50` (4) or `0xdc0` (0), because in a
  model of its own the QUANT job in front has set them. After other jobs they hold other values, and
  the card stops with an error or gives wrong results. `JoinedMain` therefore looks at which registers
  an operation's *first* job writes and resets the others. Those written only by a later job do not
  count: the first one still inherits them.
- **Unsigned operands.** Bit 31 of the matrix engine's `0x3a0` says that `a` is signed. Without it the
  engine adds 32768 to the signed code. A Softmax therefore writes its codes minus 32768 (`0x1b10` =
  -32768, `0x1b50` = 5), and the weights use all 16 bits. Signed codes would leave half the range
  unused and turn a weight past the calibrated maximum negative.

- **Weights arrive at 25 GB/s at most**, with any number of copy engines and any load size. A PLaMo 3 layer
  has 76 MB of 8-bit weights, so it cannot take less than about 3.05 ms. Up to 64 rows cost little more
  than one.

## Checks

- Offline: the engine model of the MatMul test, extended by the Softmax, finds no race on one or three
  cores, and without any one of the waits it does find one.
- On the card, on inputs that lie on the grid: the same bits as the separate models run one after
  another (4 shapes, up to 2 x 64 x 2048 x 64).
- 26 shapes (up to 32 heads, 120 rows, 2048 slots, size 576): the error against float32 attention is
  the simulator's.

Time of 64 rows, 2048 slots, size 64 (the least of four rounds):

| heads | separate models, 1 core | joined, 1 core | joined, 3 cores | Pulsar2, 1 core | Pulsar2, 3 cores |
| --- | --- | --- | --- | --- | --- |
| 2 | 2.12 ms | 0.73 ms | 0.55 ms | 0.60 ms | 0.43 ms |
| 6 | 6.71 ms | 1.63 ms | 0.90 ms | | 0.80 ms |

Two heads keep only two of the three cores busy. On Pulsar2's own grids the error is the same as
Pulsar2's or lower (0.54 against 0.62 %, 0.20 against 0.43 %, equal on the third input).

With the cache as 16-bit codes and the overlapped `split`, 6 heads take 0.62 ms on three cores and
1.15 ms on one (float32 cache: 0.82 and 1.34 ms). Pulsar2's model takes float32, so only the second pair
compares with the table.

`mlp` at the size of PLaMo 3 (2560 to 2 x 8192 to 2560, 63 MB of weights, three cores): 2.98 to 3.05 ms
for one row and 3.12 ms for 32. Pulsar2 needs 3.06 to 3.37 and 3.09 to 3.23 ms, separate generated models
4.85 and 5.10 ms. The result has the same bits as the separate models.

`decoder_attention` at the size of PLaMo 3 (width 2560, 16 heads of 128 on 4 cache heads, three cores),
random weights. The error is against float64 with the weights rounded to 8 bits:

| rows | slots | time | error of `y` |
| --- | --- | --- | --- |
| 1 | 256 | 1.01 ms | |
| 1 | 2048 | 1.70 to 1.78 ms | 0.05 % |
| 32 | 256 | 1.17 ms | |
| 32 | 2048 | 2.27 ms | 0.04 % |

There is no Pulsar2 build of the same block to compare with.

## Not done

- The two halves are not one program yet, nor is PLaMo's split of the massive channel. The sum of the
  halves at 2048 slots, about 4.7 ms, is still more than the 3.25 ms per layer (104 ms per token) of the
  Pulsar2 models in use.
- The time grows with the slots, because every pass splits the whole cache into byte planes. A cache kept
  as byte planes would not need it.
- Shapes whose scores and weights do not fit a core's memory are refused (128 rows by 4096 slots, or 128
  rows of `mlp` at the size of PLaMo 3). One head shared by several cores.
