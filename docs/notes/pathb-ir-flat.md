# The Path B IR as flat arrays (a trial)

`scripts/pathb-ir-flat.rb` holds each top-level form of the IR as two parallel Arrays instead of nested Arrays of Strings. It has two
passes of `scripts/pathb-ir-opt.rb` on that layout, `--prune-unused` and `--inline`, with the same output byte for byte. The driver
does not use it: it is there to measure what the layout is worth.

## Layout

One entry per node, in the order of the text:

- `op[i]`: a form's head, or an atom. A word of the IR (`load`, `int`, `volatile`) is a Symbol; a register `%N` is the Integer
  `-(N + 1)`; a quoted name or a number is the index of its text in `names`. A form with no head has nil.
- `span[i]`: for a form, the number of its nodes, so `i + span[i]` is what follows it; for an atom, 0.

A walk is a loop over indexes with no recursion. Words are Symbols because passes test them against literals, which mrbbc compiles
to one compare (CASE_LIT in `mrbbc-pathb.md`). Program names are Integers because passes use them as keys: a table by name is an
Array, not a Hash. The spans are relative, so a run of whole forms is copied as it is.

## The inliner

The decisions, their order and the numbers of the copies are those of `inline_pass`, whose comments give the reasons. What differs
is the work around them:

- A callee is made into a template once: its registers are numbered from 0, and its parameters, slots and labels are codes. A copy is
  one loop over the template, where `subst` built each form again and looked each atom up in a Hash.
- A function keeps the list of its calls of the module's functions. A round visits those, not the function's statements.
- A caller is written once per visit: the pieces between its expanded calls are copied whole, and then the spans of the forms around
  the calls are corrected.
- The number of references to each function is one Array, changed by each copy, not a sum over the module in each round.

Not here, and refused with exit status 3: dynamic exception specifications (`eh-spec`, C++14), `--device-module`, `--inline-policy`,
`--inline-trace`, SYCL sub-group sizes and work-group statics, and a by-value parameter without its size (old test files only;
`pathb-ir-opt.rb` writes a slot with no size for it).

## Measurements

`nfcast_nodes.cpp`'s IR (34 MB, 2.6 million nodes; 15,715 calls inlined; 57 MB written), with the driver's limits
(`--prune-unused --inline --scope-facts --max-caller=30000`). Milliseconds:

| | Read | Prune | Inline | Prune | Write | Whole run | Peak memory |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Nested, compiled by mrbbc | 1,040 | 620 | 8,740 | 1,880 | 1,200 | 12.3 s | 2,516 MB |
| Flat, compiled by mrbbc | 760 | 70 | 1,660 | 100 | 590 | 3.0 s | 633 MB |
| Flat, compiled for less memory (below) | | | | | | 3.3 s | 277 MB |
| Nested, CRuby 3.3 | 3,720 | 2,400 | 15,130 | 3,280 | 1,530 | 19.5 s | 713 MB |
| Flat, CRuby 3.3 | 2,790 | 150 | 3,730 | 270 | 930 | 7.7 s | 268 MB |

(The columns are from a build with timers, in one process, before the buffers were reused; the whole run is the program itself.)
`scripts/pathb-ir-opt-par.rb --jobs=4` takes 14.2 s for the same options.

## Memory

The arrays are 75 MB at their largest (4.9 million nodes, two values of 8 bytes). The rest of the peak is garbage that waits for a
collection, as the runtime collects after 3 times the live bytes were allocated, and buffers larger than what they hold. So:

- The buffers of a visit (the caller, the copy, the hoisted slots) are reused, and what is kept is copied to its size.
- The runtime makes the first buffer of an Array the size that was asked for (`ary_reserve` in `tests/mrbbc/runtime/mrbrt.c`); it was
  rounded up to a power of two, so a slice or a `dup` was a quarter unused on average.
- `MRBBC_VALUE=4 RT_CFLAGS=-DMRBBC_GC_GROWTH_PERCENT=50` when the helper is built: values of 4 bytes, and a collection after half the
  live bytes. With 4-byte values and 100 percent it is 375 MB and 3.1 s; with 8-byte values and 100 percent, 434 MB and 3.2 s. These
  are settings of one build: with a collection after half the live bytes (or 64 MB, if more), the nested form took 17.7 s, not 12.7 s.

The driver runs `pathb-ir-opt.rb` under CRuby for a unit of this size: the compiled helper is limited to 2.5 MB of IR
(`NFCXX_IR_OPT_MRBBC_MAX`) for its memory, about 75 bytes for a byte of IR here. The flat one takes about 8 in the small build.

## What it would take to use it

The driver also asks for `--strip-leaf-eh`, `--hoist-pure` and `--shrink-eh-frames`, between and after these passes. Until they are
written on the flat form too, their input would have to be converted, which costs what reading does. All of the driver's options
together take 14.2 s with the nested form compiled, so those passes are about 2 s of it.

`tests/pathb-ir-flat/run.sh` compares the two scripts on every IR file of the test suites, on files with one function for each rule
of the inliner, and, given files as arguments, on those.
