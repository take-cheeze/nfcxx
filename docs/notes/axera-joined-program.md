# AX650 / AX8850: joining generated operations into one program

`tools/axera/program_gen.py` puts several generated operations into one program, with no
template. Between operations the data stays in on-chip memory as 16-bit codes, so only the
first and last steps move float32 tensors, and the card is called once. There are four programs,
each for one or three cores:

- `attention`: `softmax(q @ k.T * scale) @ v` for any number of heads.
- `mlp`: norm, linear, SiLU, gate, linear, norm and the residual.
- `decoder_attention`: the attention half of a decoder layer. Norm, `qkv` projection, norms of q and k,
  rotary position, cache with grouped heads, mask, softmax, output projection, norm, residual.
- `decoder_layer`: a whole layer of PLaMo 3, with the massive channel of the residual stream kept apart.
  `tools/axera/plamo3/joined_layer.py` builds it from the checkpoint and checks it on the card.

## How it works

- `Program` holds one core's queues and memory. Its operations (`load`, `linear`, `rms`, `softmax`, ...)
  take and return `Codes` (address, shape, grid, how the codes are stored).
- `matmul` is `split` (the main engine makes byte planes of `b`) and `multiply` (the matrix engines). A
  product is still being computed when `multiply` returns. The next operation waits for it, except
  a `load`, `fetch` or `split` on other memory: `v` is split while `q @ k.T` is computed.
- Every core runs the same program. Private tensors lie in the core's third of the memory. Shared ones
  (`shared=True`) are computed by all cores together, and `meet` is the barrier before a core reads
  what another one wrote. `own` and `share_again` switch between the two.
- `fetch` and `emit` move inputs and outputs of 16-bit codes (`build(codes=...)`) with copy engine 4 alone.
- Weights go through a ring at the top of each core's memory while the previous segment is multiplied.
- **The cache is stored as the matrix engines read it**, as byte planes (`cache_inputs`), so nothing is split
  again on every pass. A position of k is one run of bytes in each plane, so new ones are appended. A position of
  v is one byte in each column, so the last positions (up to 576) are codes that are split on each pass, and the
  host moves them to the planes many at a time.
- Query heads that share a cache head are computed as more rows of one product (up to 128), so the matrix
  engines read that head once.
- The massive channel is 0 in the residual stream and has an input, an output and grids of its own. The norms
  add its square to the mean, and a projection adds its row of weights times the channel (`add_outer`).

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
  (24 heads, 10240 inner units) has 97 MB of 8-bit weights, so it cannot take less than about 3.9 ms.
- **The offset word of tensors 7, 15, 23, ... cannot be read.** A program whose main engine loads or stores the
  eighth input or output stopped the card (error `0x8030070C`), because each job first reads the tensor's 4-byte
  `_offset`, and the last one in 32 bytes fails. All offsets are 0, and Pulsar2's large models read none, so
  the first tensor's is read instead.
- **The adder's offset has 32 bits.** With zero points far from the middle and an output step near half an
  input's, it overflows and the sum saturates. Random data never showed it, real activations did.
  `fit_sums` widens such grids, and `add` refuses them.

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

`mlp` of 2560 to 2 x 8192 to 2560 units (63 MB of weights, three cores): 2.98 to 3.05 ms for one row and 3.12 ms
for 32. Pulsar2 needs 3.06 to 3.37 and 3.09 to 3.23 ms, separate generated models 4.85 and 5.10 ms. The
result has the same bits as the separate models.

`decoder_layer` at the size of PLaMo 3 on three cores, against the Pulsar2 layers in use (the least of several
runs; the Pulsar2 layers have one slot less in the one-row case, and take the cache as float32):

| rows | slots | joined | Pulsar2 |
| --- | --- | --- | --- |
| 1 | 1024 | 4.81 ms | 5.23 ms |
| 1 | 2048 | 4.85 ms | |
| 32 | 1024 | 5.46 ms | 5.62 ms |
| 32 | 2048 | 5.65 ms | 6.27 ms |

Error of the hidden state against the float model, median over the last 32 rows of a held-out prompt, both
calibrated on the same prompts:

| layer | joined | Pulsar2 |
| --- | --- | --- |
| 0 | 0.97 % | 0.96 % |
| 5 | 0.48 % | 0.52 % |
| 17 | 0.52 % | 0.56 % |
| 23 | 0.64 % | 0.68 % |

One row can be much worse than the median: 6.6 % in layer 5. (An earlier version of this note took PLaMo 3
for a model of 32 layers with 16 heads and 8192 inner units, and its Pulsar2 layers for 3.25 ms.)

## 4-bit weights

`linear(..., scales=)` takes weights that are multiples (-8 to 7) of one scale per output. The inputs stay 16-bit
codes. The weights are half the bytes, and the last segment also half the work.

- Mode `0x2205` of `0x390` is unsigned 16-bit codes times 4-bit weights, exact. Mode `0x2A05`, which Pulsar2's
  `llm_build` uses for bf16, reads the same codes with the top bit flipped. `0x370` is `0x40054` for the weights and
  `0x40010` for the biases and multipliers.
- The engine computes 32 outputs at once but stores 64 bytes, so it can store 32 codes, but only 16 float32
  sums. `llm_build` stores its sums as bf16. Here the jobs that store sums compute 2 x 32 outputs and store the first
  16 of each; the weight table of these segments is interleaved for that. Two jobs of 16 outputs work too, but
  each reads the inputs again, which cost the whole gain at 32 rows.

A PLaMo 3 layer, three cores, the least of three runs:

| rows | slots | 8-bit | 4-bit |
| --- | --- | --- | --- |
| 1 | 1024 | 4.81 ms | 2.78 ms |
| 32 | 2048 | 5.65 ms | 4.49 ms |

The card adds no error of its own, but 4 bits do. With GPTQ codes the hidden state after one layer is off by 12.8 %
(layer 0) and 10.0 % (layer 17), median over 32 rows of the held-out prompt. Exact arithmetic with the same
weights gives the same figures; 8-bit weights give 0.97 and 0.52 %.

## A cache that stays on the card

With `Shape(in_place=True)` the outputs `k_high_new`, `k_low_new` and `v_new` have the shape of the cache inputs, and a pass
writes only the first `rows` positions of each head. Bound to the cache buffer `n` positions further on, they put
the new rows at position `n`: three bindings a layer, no copies. The buffer must be longer by that offset, because the
runtime wants room for the whole tensor. The rest of the buffer stays as it is. `tools/axera/plamo3/run_joined.py` uses it
for the whole model: 61 ms per token with 4-bit weights and draft trees, against 105 ms of the Pulsar2 layers.

## Not done

- Several layers in one program. The head is still a Pulsar2 build.
- A mix of 8- and 4-bit layers or matrices chosen by the quality of the translations.
- Shapes whose scores and weights do not fit a core's memory are refused (64 rows of a PLaMo 3 layer with 2048
  slots). One head shared by several cores.
