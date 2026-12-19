# mrbbc: reference counting

Opt-in (`MRBBC_RC=1`, word layouts, precise roots); tracing is the default. The recommended mode is
`-DMRBBC_RC=1 -DMRBBC_RC_DEFERRED=1 -DMRBBC_RC_COLLECT=1`, lowered with `--rc-heap-counts`.

## Header

The count is 7 bits of the header's `block` half-word (bits 9-15; bits 0-8 are the pool's size class), so it adds no bytes,
in the wide header or the 4-byte one (`MRBBC_NARROW_HDR`). A count that reaches 127 sticks; only a trace frees that object.
The 4-byte header and 8-byte cells find the pool's objects by the live bits and the object set, so they work under precise
roots as under the conservative scan.

## Who counts what

Deferred counting: only edges inside the heap are counted.

| Holder | Counted | Why it keeps the object |
|---|---|---|
| ivars, Array/Hash items and default, Range, Complex, MatchData, closure `self`/data/frame owners, constants | yes | the count |
| registers, frame slots, C locals, method arguments, block arguments, result registers | no | a drain pins every registered frame |
| globals, class variables, `$!` and the raise/throw/break values, `mrbbc_gc_register`ed values | no | pinned as roots |
| switched-out fibers, heap frames of live closures | no | pinned |
| native code's C locals (`mruby_compat`) | no | the native arena, released when the method returns or on a raise |
| values in a C++ struct | no | the struct's mark callback (`mrb_data_type` ivar table), run at each drain |

So an argument is borrowed and a returned value is moved without any code: there is no inc/dec pair to elide in the lowered
code, and immediates (small integers, symbols, nil, true, false) are skipped by the tag test. The only hooks are at the heap
stores the lowered code does inline (`--rc-heap-counts`: SETIV and the Array item store). `--rc-counts` (frames counted) is
for the verifier and hosts where the code size does not matter: it grew the Wio's lowered world by 73%.

A native that keeps an `mrb_value` anywhere else (a C static, a `malloc`ed struct with no mark callback) must
`mrb_gc_register` it, as under mruby.

## Freeing

A count of zero puts the object on the zero-count table. A drain, run after `MRBBC_RC_DRAIN` bytes of allocation (4096 on a
small target, 64 KiB hosted), pins the roots and frees what has no count and no pin. Children go to the same table, so a long
chain is freed by a loop, not by recursion. `dfree` and `release` run there: at a fixed point of the program's allocation
sequence, not at the instant the last reference goes.

A drain that freed something also rebuilds the pool's free lists from the live bits (`pool_rebuild`, as after a trace):
free cells are joined and a chunk with no live object goes back to `malloc`.

## Cycles

Counts never free a cycle (object graphs, and closures kept in a local they capture) or a stuck count.
`MRBBC_RC_COLLECT=1` keeps the tracing collector for them: a drain that leaves more than the tracer's usual growth threshold
live is followed by a full trace, as are `GC.start` and an allocation that finds no memory. It first takes the unreached
objects' references off the reached ones, then sweeps everything unreached. `MRBBC_RC_CYCLES=1` reports the cycles.

Without `MRBBC_RC_COLLECT` they leak. `MRBBC_RC_TRACE_BACKUP=1` alone is a check, not a collector: it keeps counted garbage
(`MRBBC_RC_CHECK=1` aborts on a count that runs low).

## Not yet

- Freeing at the instant a count reaches zero (needs counted frames).

## Cost on the Wio Terminal

Renode's model of the board, on one game's maps:

| | tracing (conservative) | counting (deferred, collect, 4-byte header) |
|---|---|---|
| heap peak, map 371, 30 frames | 90,980 B | 96,628 B |
| heap peak, menu sweep, median of 29 maps | 127,524 B | 136,212 B |
| maps out of memory in that sweep | 2 | 3 |
| instructions a frame, map 371, idle | 2.70 M | 2.44 M |

What counting still holds at a peak includes closures and their heap frames that refer to each other (a frame's slot holds
no count), which wait for a trace, and the zero-count and pin tables (about 2 KB). In an experiment, a trace at every drain
took 3.3 to 5.5 KB off the peak for about 6% more instructions.

Tracing stays the default.
