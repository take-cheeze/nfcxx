# AX650 / AX8850: joining generated operations into one program

`tools/axera/program_gen.py` puts several generated operations into one program, with no
template. Between operations the data stays in on-chip memory as 16-bit codes, so only the
first and last steps move float32 tensors, and the card is called once. The first program is
attention, `softmax(q @ k.T * scale) @ v`, for any number of heads on one or three cores.

## How it works

- `Program` holds one core's queues and memory. `load`, `matmul`, `softmax` and `store` take and
  return `Codes` (address, shape, grid, how the codes are stored).
- A product is still being computed when `matmul` returns. The next operation waits for it, except
  a `load` into memory the product does not use: that is how the next head's `q` and `k` are read
  while the current head is multiplied. Tiles of a product overlap in the same way.
- On three cores every core runs the program for its own heads, in its own third of the memory.
- `into=` uses the memory of codes that are no longer needed.

## What the hardware needs

- **A job inherits registers.** The Softmax never writes `0x1b50` (4) or `0xdc0` (0), because in a
  model of its own the QUANT job in front has set them. After a MatMul's jobs they hold other values,
  and the card stops with an error or gives wrong results. `BEFORE_SOFTMAX` and `BEFORE_SPLIT` list
  what has to be set. An operation added to `Program` needs the same check.
- **Unsigned operands.** Bit 31 of the matrix engine's `0x3a0` says that `a` is signed. Without it the
  engine adds 32768 to the signed code. A Softmax therefore writes its codes minus 32768 (`0x1b10` =
  -32768, `0x1b50` = 5), and the weights use all 16 bits. Signed codes would leave half the range
  unused and turn a weight past the calibrated maximum negative.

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

## Not done

Shapes whose scores and weights do not fit a core's memory are refused (128 rows by 4096 slots).
Rotary position, the key/value cache update, norms and linear layers as `Program` operations; one
head shared by several cores.
