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
- A pointer parameter `p` is a memory port (`o_p_addr`, `i_p_rdata`, `o_p_we`, `o_p_wdata`) on a synchronous RAM of
  `--depth` elements outside the module. An index outside it stops the module with `o_error`.
- A scalar parameter is an input. `i_start` starts a call, `o_done` and `o_result` end it.

## Accepted subset

Integer and `bool` values, `+ - *`, bit operations, comparisons, conversions, loops and branches, and loads and stores
indexed from a pointer parameter. Everything else is refused with exit 3, among them: calls, division, shifts,
`switch`, local arrays, globals, pointer arithmetic other than indexing and floating point.

## Measured

`tests/veryl/hls`, `--depth=64`. Cycles are from Verilator (`clip` depends on the data: the last trial). Cells are from
Yosys `synth_gowin` `stat` of the module alone. "Before" is the first version, with one operation per state.

| Kernel | States | Cycles | Flip-flops | LUTs | ALU | MULT18X18 |
| --- | --- | --- | --- | --- | --- | --- |
| `dot` before | 15 | 773 | 243 | 91 | 90 | 1 |
| `dot` | 3 | 130 | 134 | 118 | 90 | 1 |
| `clip` before | 27 | 1100 | 417 | 193 | 184 | 0 |
| `clip` | 6 | 318 | 233 | 815 | 211 | 0 |
| `mix` before | 41 | 3831 | 599 | 446 | 301 | 0 |
| `mix` | 10 | 1146 | 333 | 368 | 327 | 0 |
| `fir` (16 taps, 64 samples, 904 multiply-adds) | 5 | 2906 | 137 | 199 | 258 | 1 |
| `matmul` (8x8, 512 multiply-adds) | 5 | 1170 | 168 | 248 | 379 | 1 |

Chaining lengthens the logic paths. Placed and routed with a block RAM on each port (a throwaway harness, not in the
repository), `nextpnr` reports for `dot` 221 MHz before and 188 MHz now, `clip` 227 and 102 MHz, `mix` 205 and
193 MHz; all are above the board's 27 MHz. For `clip` and `mix`, before and after alike, it also reports hold-time
violations on paths into the RAM addresses, whose cause has not been looked into.

`fir` and `matmul` have no first-version figures. In the same harness `nextpnr` reports 165 and 134 MHz for them, with
no hold-time violations. `fir` takes about 3 cycles for each multiply-add because `k < 16 && k <= n` becomes a branch
with a `phi`, which ends the state: with the bound computed before the loop it takes 2002 cycles.

Yosys maps `dot`'s 32-bit multiply of two sign-extended `int16_t` to one 18-bit multiplier without help.

## Not done

- Nothing has run on the Tang Nano 20K. There is no top level that connects the memory ports to block RAM.
- No pipelining, bit-width narrowing or resource sharing. No limit on the logic chained into one cycle.

## Aliasing

Each pointer parameter has its own RAM, so two arguments that point into the same array in C++ do not behave the same here.
