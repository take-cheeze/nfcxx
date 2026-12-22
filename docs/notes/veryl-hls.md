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
- One register per SSA value. Each arithmetic operation, comparison and jump takes one state, a load two (address, then
  data) and a store one. Conversions are wires. A `phi` is assigned on the edge into its block.
- A pointer parameter `p` is a memory port (`o_p_addr`, `i_p_rdata`, `o_p_we`, `o_p_wdata`) on a synchronous RAM of
  `--depth` elements outside the module. An index outside it stops the module with `o_error`.
- A scalar parameter is an input. `i_start` starts a call, `o_done` and `o_result` end it.

## Accepted subset

Integer and `bool` values, `+ - *`, bit operations, comparisons, conversions, loops and branches, and loads and stores
indexed from a pointer parameter. Everything else is refused with exit 3, among them: calls, division, shifts,
`switch`, local arrays, globals, pointer arithmetic other than indexing and floating point.

## Measured

`tests/veryl/hls`, `--depth=64`. Cycles are from Verilator; cells are from Yosys `synth_gowin` `stat`, without the RAMs.

| Kernel | States | Cycles | Flip-flops | ALU | MULT18X18 |
| --- | --- | --- | --- | --- | --- |
| `dot` (64 `int16_t` pairs) | 15 | 773 | 243 | 90 | 1 |
| `clip` (64 `int32_t`, stores) | 27 | 1100 (last trial; depends on the data) | 417 | 184 | 0 |

Yosys maps `dot`'s 32-bit multiply of two sign-extended `int16_t` to one 18-bit multiplier without help.

## Not done

- No timing check: neither module has been placed and routed, so no clock frequency is known.
- Nothing has run on the Tang Nano 20K. There is no top level that connects the memory ports to block RAM.
- No optimization: empty jump states, no chaining of operations in a cycle, no bit-width narrowing, no resource sharing,
  no pipelining.

## Aliasing

Each pointer parameter has its own RAM, so two arguments that point into the same array in C++ do not behave the same here.
