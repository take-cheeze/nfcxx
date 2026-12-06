# nfcuop kernel generators as scripts (`render_script`, `scripts/uopgen`)

The C code generator of nfcuop (`render_c`, `render_hexagon`, `lib/uop/nfcuop_cgen.cpp`) is C++, so trying a change to the generated code
means rebuilding the library and relinking the program that uses it: 7 s for `nfcuop_cgen.cpp` alone at `-O2`, about 30 s with the
test flags (ASan and UBSan) and a relink. tinygrad keeps its code generator in Python and edits take effect on the next run; this is that
for nfcuop, in Ruby (the language of the repository's other tools: `flatlink.rb`, the Path B emitters, the mruby scripts). The graph goes
out as JSON, a Ruby script writes the C program, and the library compiles and runs it as before:

    nfcuop::CProgram p = nfcuop::render_script({root}, "scripts/uopgen/uopgen.rb", {"hexagon", {"--tile=4"}});
    auto m = nfcuop::CModule::compile(p);      // or HexagonModule::build(p) for target "hexagon"

The script renders a 300-line program in about 75 ms (most of it Ruby's start), so an edit to `scripts/uopgen/render.rb` reaches the next test run with no build.

## The interface

- `graph_json(roots)` (`nfcuop_cgen.hpp`): every node of the graph once, sources first, as
  `{"op": "ADD", "dtype": "int32", "shape": [2, 3], "arg": [...], "src": [indices]}`, with `"name"` for a `VAR` and `"value"` for a `CONST`,
  plus `"roots"` (node indices, in order) and `"inputs"` (the `VAR` names sorted: the order of `in` in `nfcuop_run`). A constant is exact: a
  decimal integer, or C's `%a` hexadecimal float (`"inf"`, `"-inf"`, `"nan"`). The op and dtype names are `name(Op)` and `name(DType)`.
- `render_script(roots, script, {target, args})` runs `script --target=<host|hexagon> args...` with the JSON on stdin. The interpreter
  follows the extension: `.rb` with `$NFCUOP_RUBY` (default `ruby`), `.py` with `$NFCUOP_PYTHON` (default `python3`), anything else as a
  command, so a generator can be written in any language. The script answers with `key value` lines (`kernels`, `vector_kernels`, `temporaries`, `arena_bytes`, and one
  `kernel <name>` per loop nest, in order), a line `source`, and the C source to the end. The source defines `nfcuop_run` with
  `render_c`'s static ABI; the library fills in `inputs` and `outputs` from the graph. An unknown header key, a missing `source` line or a
  non-zero exit status is an `Error`, which carries the script's stderr.
- The programs are static (the graph's sizes; no symbols at run time).
- In the numpy layer: `NFCUOP_KERNEL_SCRIPT=scripts/uopgen/uopgen.rb` makes the C back end (`ut::Session::Backend::C`) use the script
  for every static program, with the words of `NFCUOP_KERNEL_SCRIPT_ARGS` as more arguments. Programs with run-time sizes stay with
  `render_c`.

## `scripts/uopgen`

`graph.rb` reads the JSON, `render.rb` is the renderer, `uopgen.rb` the command line (CRuby 3.x, standard library only):

    ruby scripts/uopgen/uopgen.rb --target=hexagon --tile=4 --c graph.json   # only the C source, to read it

`render.rb` is a port of `render_c` and `render_hexagon` for static programs: the same fusion, materialization, arena plan, helpers and
HVX vector forms (`docs/notes/uop.md`, "C rendering"; `docs/notes/uop-hexagon.md`). With no options it writes what the library writes,
byte for byte after the first line (a comment), which is the base an experiment starts from. One known difference: `render_c` gives an
intermediate whose dimension has an unknown symbolic meaning a `malloc` of its own even in a static program, and the script, which sees only
sizes, places every intermediate in the arena.

Options (experiments; none changes a value):

- `--tile=N` (Hexagon): register tiling of vector reductions. A vector reduction whose output has a row dimension with at least `N` elements
  above the lane dimension computes `N` rows at once, with one vector accumulator per row in one reduction loop, so the operand shared by
  the rows (the `B` row of a matmul) is loaded once for all of them. Leftover rows and the scalar tail are as before. The kernel name gets
  `[tile N]`.
- `--no-vector` (Hexagon): every loop nest scalar.

## Checks

`script_runs` in `tests/uop/test_hexagon.cpp`, when `ruby` is there: for every batch, the script's Hexagon source equals
`render_hexagon`'s and its host source equals `render_c`'s (when `render_c` places every intermediate in the arena), with the same kernel
names, counts and arena size. Each batch is also rendered with `--tile=2`, `3` and `4`. The 9 programs that tile something (the random
graphs, the matmuls and the numpy layer's `relu(x @ w + bias)`) join the batches: run on the host against the interpreter bit for bit, and
built for Hexagon with the HVX checks on their assembly, then run under qemu-hexagon in CI. An unknown option is an `Error`. Also run by
hand with `NFCUOP_KERNEL_SCRIPT` set: `test_nn` (157 checks) and `np_compat` (its results byte-identical to `render_c`'s).

## What tiling does (static counts; executed packets in `docs/notes/uop-hexagon-measure.md`)

An `[8,64] @ [64,128]` int32 matmul, compiled by clang-18 (`-mv68 -mhvx -O2`): in the innermost hardware loop, `--tile=1` has 2 HVX loads per
vector multiply (an unaligned load is two `vmem` and a `valign`) and 2.75 to 3.0 packets per vector multiply. `--tile=4` has 0.5 loads per
vector multiply and 2.4 packets per vector multiply. Nothing has been timed on a device.

Executed under qemu-hexagon, the picture is different (`docs/notes/uop-hexagon-measure.md`): for the plain matmul, `--tile` saves
nothing (`--tile=4` costs 11% more packets), because the loop is bound by HVX's two-instruction 32-bit multiply, not by loads. For the
numpy layer's matmul, `--tile=2` cuts packets by 28%.

Next experiments: aligned vector loads where the offsets are multiples of 32 elements (the loads are `memcpy`s, so clang cannot assume
alignment and emits the `valign` pairs), and qf32 float vectors (`docs/notes/uop-hexagon.md`), both for the script first.
