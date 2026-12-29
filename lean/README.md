# lean/: Lean 4 side of the nfcxx IR

`nfcxx_ir` reads the text form of the Path B mid-level IR (`tests/pathb-ir/*.ir`, written by
`be/nfcxx_ir.c`; format in `docs/notes/pathb-stage2.md`). This is stage 4 of the Path B plan
(`docs/DESIGN.md`): the first piece is the parser and the checks on the text, before any semantics.

- `NfcxxIR/SExp.lean`: s-expression reader and printer. Atoms keep their source text.
- `NfcxxIR/Top.lean`: string-literal decoding; the `ir-module`, `global`, and `function` forms.
- `Main.lean`: `nfcxx_ir check FILE...` and `nfcxx_ir print FILE`.

Build and test (Lean 4 via elan; the toolchain is pinned in `lean-toolchain`):

    cd lean && lake build nfcxx_ir
    ../tests/lean/run.sh   # skips with a message when lake is not installed

Status: builds with Lean 4.14.0 (lake 5.0.0) and passes `tests/lean/run.sh`: the 104 goldens in `tests/pathb-ir`
parse, round-trip, and decode to the typed AST; the 4 malformed inputs in `lean/tests/bad` are
refused; and the functions in `lean/tests/sem` give their expected outcomes.

`NfcxxIR/Semantics.lean` is the executable semantics of a subset of the IR: integer types, registers,
constants, the wrapping, checked and bitwise integer operators, comparisons, `iconv`, same-width `bitcast`,
`eval` of a value, and the structured statements (`let`, `set`, `if`, `loop`, `block`, `switch` with its
top-level `case` and `default` labels, `break`, `continue`, `return`, `unreachable`, `trap`). A form outside
the subset gives `stuck` with its reason, naming the form; it is never skipped. Stack slots of integer type
(`load` and `store` through a local) are modelled, and so are block pointers into the slots: `offset`, and
`load` and `store` through a pointer, the aggregate `copy` between two of them (memmove, with the stored pointers
in the range), and the equality of pointers (`eq` and `ne`) and the order of two pointers into one block. A slot is a
block of the byte size its declaration gives; its bytes are
little-endian, and a load or store reads or writes the bytes at its offset with its own width. A null
dereference and an access past the end of a block are traps ("null dereference", "pointer out of bounds");
the operations that are undefined in C++ trap, and the rest of what is not modelled is stuck, with the reason.
Globals (`@"x"`) are blocks too, of the size of their `(global ...)` declaration: a byte that no write has set takes
the initial value of the initializer (its integer scalars and zero runs), and otherwise is unwritten. Their state is
kept across calls, so a store in a callee is seen by its caller. An extern global (no definition in the module) and a
pointer to a slot stored in a global are stuck. Calls of functions of the same module are modelled: the arguments are
bound to the parameters of a fresh environment, and the callee's return value is the value of the call. Calls of
functions outside the module, function addresses, `(data ...)` symbols, floats, exceptions, `goto` and labels nested
inside a switch arm are the next steps. Values are integers reduced into their type after each operation; the
run is fuel-bounded, and so is the nesting of calls.

    nfcxx_ir run FILE FUNCTION   # run a function without parameters: value, trap or stuck
                                 # (FUNCTION may be main; the functions of FILE are available to its calls)
    tests/lean/run.sh            # also runs the IR functions in lean/tests/sem with their known outcomes

The checker also builds with nfcxx itself (LeanPathB -> Path B -> QBE) and must agree with the lake build on every
golden and command: `tests/lean-pathb/selfhost/run.sh` (docs/notes/lean-pathb.md, "Self-hosting the IR checker").

## Locked statements (`Spec/`)

The statements of the theorems cited below, and the axioms under their proofs, are kept in `Spec/statements.txt` and
compared with what Lean has on every run of `tests/lean/statements/run.sh`: a statement cannot be weakened to get a
proof through without that file changing (`Spec/README.md`).

## A proved lowering (`PathBProved/`)

The step from Lean's compiled code to the dump of the Lean front end, for functions built from numbers, constructors
and their fields, `cases`, join points, calls, string literals and some helpers of the runtime: the lowering as a
plain function, a meaning for both sides, and `compileProg_correct`. The exporter writes those functions with it.
What it says, what stays trusted and the test are in `docs/notes/lean-pathb.md`, "A proved lowering".

## The integer operators against the C++ draft (`NfcxxIR/CxxInt.lean`)

The semantics above is nfcxx's own reading of what the IR's integer operators mean. `CxxInt.lean` states what the C++
working draft says about the same operations, without using those definitions (ranges, congruence modulo `2^N`, Lean's
`Int.tdiv`, `Int.tmod`, `Int.fdiv` and `Nat.testBit`), and proves that the two agree for operands that are values of
the operator's type:

| Draft | IR | Theorem |
|---|---|---|
| [conv.integral]/3: the unique value congruent modulo `2^N` | `iconv`, same-width `bitcast` | `iconv_converts`, `converts_unique` |
| [expr.pre]/4: a result out of range is undefined | `cadd csub cmul cneg` (signed) | `checked_agrees`, `cneg_agrees` |
| [basic.fundamental]/2: unsigned arithmetic modulo `2^N` | `wadd wsub wmul wneg` (unsigned) | `wrapping_unsigned`, `wneg_unsigned` |
| the same on signed types under `-fwrapv` | `wadd wsub wmul wneg` (signed) | `wrapping_refines`, `wneg_refines`: the draft's value wherever it has one |
| [expr.mul]/4: truncated quotient and its remainder; a zero divisor or an unrepresentable quotient is undefined | `cdiv crem` | `cdiv_agrees`, `crem_agrees`, with `quot_rep_iff`: the only unrepresentable quotient is the smallest value by `-1` |
| [expr.shift]/1-3: the count's range, `<<` modulo `2^N`, `>>` rounding toward negative infinity | `cshl cshr` | `shift_traps`, `cshl_spec`, `cshr_spec` |
| [expr.unary.op]/10: ones' complement | `not` | `bnot_spec` |
| [expr.bit.and], [expr.xor], [expr.or]: bit by bit on the two's complement patterns | `and or xor` | `bitwise_spec` |
| [expr.rel], [expr.eq] | `eq ne lt le` | `cmp_spec` |

`evalBin_rep` and `evalUn_rep` close the loop: a result is again a value of its type. Proving that found one hole,
now closed: `cneg` on an unsigned type gave `-a`, which is not a value of the type; it is stuck now (the checked
forms are for signed types).

Not covered: the choice of IR type and operator for a C++ expression (integral promotions and the usual arithmetic
conversions happen in EDG before the IR is written), floats and pointers. The statement of the draft's rules is
nfcxx's own text; the approach follows `https://github.com/robobryce/cpp-lean`, from which no code is taken (it has
no license, and it pins a newer Lean).

## Reorderings (`NfcxxIR/Poly.lean`)

A verified validator for reordered instances, after PolCert (arXiv 2612.08368; `docs/notes/uop-validate.md`). `valid src tgt`
holds when `tgt` runs `src`'s instances, each once, with every conflicting pair in the same order; `valid_sound` proves that
`tgt` then ends in `src`'s state, for any meaning of the instances that respects their read and write locations.

    nfcxx_ir poly FILE...   # traces from scripts/uopgen/uopgen.rb --validate --trace=FILE

## Autograd (`Autograd/`, `onnx_autograd`)

Reverse-mode differentiation of a straight-line tensor program, with the gradient emitted as more instructions of the
same kind (ONNX nodes), and a proof that the emitted gradient is right. The function that is proved, `backward`
(`Autograd/Graph.lean`), is the function that runs: `onnx_autograd` and the library build call it, and nothing is
copied out of the proof into another language.

- `Autograd/Algebra.lean`: a commutative ring by its axioms (no Mathlib), finite sums, tensors as functions of a
  multi-index, the inner product over a shape, and the adjoint identities everything else rests on: the matrix
  product and the transpose (also with leading batch axes), broadcasting against summing over the broadcast axes,
  squeeze against unsqueeze, reshape against the reshape back (a sum over a shape is the sum over its row-major
  positions), reading through an index table against adding through it, and the symmetric Jacobian of softmax.
- `Autograd/Graph.lean`: the instructions, their values (`evalOp`), their tangents (`tanOp`: the table of
  derivatives, which is the specification), the shape check (`wfProg`) and `backward`. The instructions:
  `add sub mul div neg ident`, `exp tanh sigmoid relu sign recip sqrt log`, `softmax logsoftmax`, `matmul transpose`
  and their batched forms, `expand sumTo`, `squeeze unsqueeze reshape`, `take put` (an index table along the last
  axis, with padding), `rmax rmaxsel` (a maximum and where it is attained), `abs erf softplus`, `scale shift` (by a named constant), and
  the constants `ones konst`.
- `Autograd/Correct.lean`: `backward_correct`. For a program that passes `wfProg`, any input values, any seed `g` and
  any input tangents `d`, the sum over the inputs of `⟨grad j, d j⟩` equals `⟨g, tangent of the output along d⟩`: the
  gradients are the transpose of the derivative. It holds in every commutative ring, for every choice of the
  uninterpreted functions (the transcendental ones, `recip`, the constants, softmax and the maximum), for programs
  of any length and tensors of any size, and depends on `propext` and `Quot.sound` only.
- `Autograd/Text.lean`, `AutogradMain.lean`: the text format and `onnx_autograd FILE`. The text layer rewrites ONNX
  operators into the instructions above before `backward` sees them: broadcasting operands get an `expand`; `Gemm`
  is transposes, a product and a sum; `ReduceMean` a sum times a constant; `LayerNormalization`,
  `InstanceNormalization` and inference `BatchNormalization` the means, square root and division they are defined
  by; `Conv` (two spatial axes, any stride, dilation and padding, no groups) a `take` through the table of its
  windows, a reshape and a batched matrix product; `AveragePool` the same `take` and a mean; `MaxPool` the `take`
  and a maximum. A value the rewriting added and the gradient reads is printed as a node of its own.

- `AutogradCheck.lean` (`onnx_autograd_check FILE...`): the two ends outside the proof, tested against the proved
  middle. The way in rewrites the caller's ONNX nodes into instructions and the way out writes the emitted
  instructions as ONNX nodes (`Autograd/Emit.lean`); neither is one to one, so they are compared by what they compute,
  over the integers, with arbitrary integer functions for the ones the theorem leaves open. Each node of the caller,
  run as ONNX defines its operator, must give the value the program has under that name; and the emitted nodes, run
  by ONNX's rules, must give the adjoints the instructions give when run by `evalOp`. `tests/lean-pathb/autograd/nodes.sh`
  does both for every case. It is a test at one point, not a proof, and it is not run when a gradient is asked for.

What the theorem does not cover: the text layer (names in, lines out, and the rewriting above, the window table of a
convolution included); that `evalOp` is what an ONNX runtime computes for these operators; floating point (the proof
is over a ring); and the derivative table itself, which is the definition of "derivative" here. That table has three
conventions where no derivative exists: `relu' = sign ∘ relu` (0 at the kink), `sign' = 0`, and a maximum's tangent
is the sum over every place it is attained (so a tie gets the adjoint at each tied place). The text layer also rewrites `LeakyRelu`, `Elu`, `PRelu`, `Max`, `Min`, `Clip`,
`ReduceMax`/`ReduceMin`, `Where` and a general `Index` table (slices, pads, gathers, permutations) into those
instructions. Not there: three spatial axes, training-mode `BatchNormalization`, symbolic dimensions.

    cd lean && lake build Autograd onnx_autograd      # checks the proofs
    .lake/build/bin/onnx_autograd ../tests/lean-pathb/autograd/cases/mlp.txt
    ../scripts/lean-pathb-run.sh -o onnx_autograd AutogradMain.lean main                               # nfcxx build
    ../scripts/lean-pathb-run.sh -l libonnx_autograd.so AutogradMain.lean Nfcxx.Autograd.differentiateText
    ../scripts/lean-pathb-run.sh -s bundle AutogradMain.lean Nfcxx.Autograd.differentiateText   # sources for a wheel build
    ../scripts/lean-pathb-run.sh -c cbundle AutogradMain.lean Nfcxx.Autograd.differentiateText  # portable C: macOS, Windows, wasm
    ../tests/lean-pathb/autograd/run.sh               # the three builds agree on every case
    ../tests/lean-pathb/autograd/nodes.sh             # the nodes in and the nodes out against the instructions

The last build is a shared library for a host program (onnxsim): the host calls `leanrt_call_string` with the program
text and gets the gradient lines back (docs/notes/lean-pathb.md, "Library entry").

## `Arith`: symbolic sizes, integer accumulators and their rescaling, loops, memory and views

Arithmetic onnxsim runs, proved for all inputs. As with the autograd, the proved definitions are the ones compiled.

- `Arith/Poly.lean`: polynomials with integer coefficients in the sizes of a model (`batch*seq + 1`). For every value of
  the sizes, `add`, `sub` and `mul` are the operations on the values; `divide a b = some q` means `q * b = a`; `equal`
  answers "yes" or "no" only when that holds in every run; and, for sizes of at least 1, `nonneg` and `compare` order
  polynomials as their values are. They may answer "unknown": that they answer whenever they could is not claimed.
- `Arith/Accum.lean`: the 32-bit accumulator of an integer matrix product or convolution, `b + Σ w_k * d_k`, for sums
  of any length. `range_sound` and `range_attained`: the least and greatest value over all activations in a box;
  `noWrap_iff`: the test for wrap-around is true exactly when the wrapping machine is right for every activation. The
  same with padding and with a zero point chosen at run time, and the longest sum that cannot wrap (`maxDepth_u8s8`:
  66311 for uint8 by int8 within ±127).
- `Arith/Loop.lean`: how many passes an ONNX `Loop` makes, when that can be told without running it. `trips_correct`:
  if `trips` answers `n`, the loop makes exactly `n` passes in int64 arithmetic that wraps around, whatever the values
  it could not read are.
- `Arith/Plan.lean`: places of tensors in one block of memory, largest first into the tightest gap, with reuse in
  place. For every input: each tensor gets one place (`plan_covers`, `plan_member`), two tensors whose lifetimes meet
  do not overlap (`plan_apart`) unless one took over the place of the other, which then was read for the last time
  (`plan_handover`), and all fit in the arena (`arena_bounds`). That the arena is the smallest possible is not claimed,
  and not so.
- `Arith/View.lean`: a chain of Reshape, Transpose, Expand, Slice and Identity as one operator. `fold_correct`: for
  every value of the sizes, if the chain runs, its result has the shape given and, element by element, is what the one
  operator named (`identity`, `reshape`, `transpose`) makes of the input. `none` and `irreducible` claim nothing about
  the elements. Every axis that is sliced must have fewer than 2^62 elements.
- `Arith/Affine.lean`: two layers `Σ w_k x_k + b` over the same inputs, each followed by `y * s + t` per channel. `near`
  decides whether their outputs are within a tolerance for every input in a box, or for every input (`near_correct`), in
  exact arithmetic. It is what a fusion of BatchNormalization, Mul or Add into a Conv or MatMul has to keep.
- `Arith/Reach.lean`: how far apart two networks can be. A fact about one tensor of each is the range of its elements,
  if known, and the greatest difference. `layer_holds` carries it through two layers with different constants, and
  others through limits (`floorAt_holds`, `ceilAt_holds`), sums, maxima, means and choices of elements. The bound is
  right (`within_holds`), not the least one: it grows with the weights of each layer.
- `Arith/Rounded.lean`: two layers whose constants differ by rounding alone. `rounded_holds`: on the same input the
  outputs differ by at most `r` times the sum of the magnitudes of all terms, whatever the input is.
- `Arith/Close.lean`: which operators keep tensors close, in the sense `|a - b| ≤ t + r * |b|`. The greatest and the
  least of some elements do (`greatest_close`, `least_close`), so Relu, Clip and MaxPool do.
- `Arith/Graph.lean`: values of two graphs that are computed the same way. Someone else finds the numbering; `check`
  confirms it, and `same_value` says that values of one number are equal, whatever the operators do.
- `Arith/Requant.lean`: the rescaling of an accumulator to its output type, `clamp (rint (fl (fl acc * m32)) + zy)`
  with 32-bit floats against the same with exact numbers. `fl` is proved to be the rounding of IEEE 754 to 24 bits:
  nearest (`fl_nearest`), half to even (`fl_even`). `differ_iff`: `compare` lists exactly the accumulators of a range
  where the two outputs differ; `within_one_iff`: it says whether any is off by more than one. `product_error`: the
  relative error of `fl (fl acc * fl s)`. Exponents have no bounds in the model, which the request checks for.
- `Arith/Text.lean`: the text requests and answers. Not proved. Nor is that the caller hands over the right numbers
  (for an accumulator, the sums of the positive and of the negative weights; for memory, who reads a tensor last).

      cd lean && lake build Arith proved_arith
      .lake/build/bin/proved_arith 'arith mul/512 0,3/1 0 1,-2' 'arith range -255 255/100 50 0'
      ../tests/lean-pathb/arith/run.sh

## `Vision`: ffmpeg and OpenCV filters as ONNX

A chain of filters on an 8-bit plane to an ONNX graph with the same output in every bit (`docs/notes/vision-onnx.md`).

- `Vision/Image.lean`: the filters, after their C source. `Vision/Onnx.lean`: the ONNX operators. Both are specification.
- `Vision/Lower.lean`, `Vision/Correct.lean`: filters to nodes, and `lower_correct`.
- `Vision/Fuse.lean`: fewer and cheaper filters (`fuse_correct`), and the whole, `compile_correct`.
- `Vision/Text.lean`: requests and answers. Not proved.

      cd lean && lake build Vision vision_onnx
      .lake/build/bin/vision_onnx '1080 1920' hflip 'cv.gaussian 5' negate
      ../tests/lean-pathb/vision/run.sh
