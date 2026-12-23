# The Path B IR as flat arrays (a trial)

`scripts/pathb-ir-flat.rb` holds an IR module as two parallel Arrays instead of nested Arrays of Strings, and has one pass on that
layout, `--prune-unused`. Its output is that of `scripts/pathb-ir-opt.rb --prune-unused`, byte for byte. The driver does not use it:
it is there to measure what the layout is worth before more passes move to it.

## Layout

One entry per node, in the order of the text:

- `op[i]`: a form's head, or an atom. A word of the IR (`load`, `int`, `volatile`) is a Symbol; a quoted name, a register or a number
  is an Integer, the index of its text in `names`. A form with no head has nil.
- `last[i]`: for a form, the index just past its last node; for an atom, 0.

So a scan of a function's body is a loop over indexes with no recursion, and `last` skips a form. Words are Symbols because passes
test them against literals, which mrbbc compiles to one compare (CASE_LIT in `mrbbc-pathb.md`). Program names are Integers because
passes use them as keys: a table by name is an Array, not a Hash.

## Measurements

`nfcast_nodes.cpp`'s IR (34 MB, 2.6 million nodes; 7,437 of 12,293 functions and objects stay), the whole run with reading and writing:

| | Nested, time | Flat, time | Nested, peak memory | Flat, peak memory |
| --- | ---: | ---: | ---: | ---: |
| Compiled by mrbbc | 1.95 s | 1.0 s | 1,293 MB | 223 MB |
| CRuby 3.3 | 5.6 s | 3.3 s | 553 MB | 107 MB |

Of the compiled flat run, reading is 0.73 s, the pass itself 0.07 s and writing 0.30 s. The text at both ends is now nearly all of
the time, so one pass alone gains little in a pipeline that still parses into nested Arrays before it: the gain comes when passes
that follow each other share the flat module.

## What is not shown yet

The prune only reads the module and selects top-level forms. A pass that rewrites (the inliner, SROA) has to build new nodes, and
inserting into the middle of flat arrays is a copy; such a pass would write a second module as it reads the first. Its cost is not
measured.

`tests/pathb-ir-flat/run.sh` compares the two scripts on every IR file of the test suites.
