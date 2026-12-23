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
  multi-index, the inner product over a shape, and the adjoint identities: of the matrix product and the transpose,
  and of broadcasting (`texpand`) against summing over the broadcast axes (`tsumTo`), for any rank.
- `Autograd/Graph.lean`: the instructions, their values (`evalOp`), their tangents (`tanOp`: the table of
  derivatives, which is the specification), the shape check (`wfProg`) and `backward`. The instructions are `Add`,
  `Sub`, `Mul`, `Div`, `Neg`, `Identity`, `Exp`, `Tanh`, `Sigmoid`, `Relu`, `Sign`, `Reciprocal`, `Sqrt`, `Log`, a
  tensor of ones, `MatMul` and `Transpose` of matrices, `expand` (ONNX `Expand`) and `sumTo` (`ReduceSum` over
  leading axes and, keeping the axis, over axes of size 1 in the target).
- `Autograd/Correct.lean`: `backward_correct`. For a program that passes `wfProg`, any input values, any seed `g` and
  any input tangents `d`, the sum over the inputs of `⟨grad j, d j⟩` equals `⟨g, tangent of the output along d⟩`: the
  gradients are the transpose of the derivative. It holds in every commutative ring, for every choice of the
  transcendental functions (`recip` among them: division is `a * recip b`), for programs of any length and tensors
  of any size, and depends on `propext` and `Quot.sound` only.
- `Autograd/Text.lean`, `AutogradMain.lean`: the text format and `onnx_autograd FILE`. The text layer rewrites three
  things into the instructions above before `backward` sees them: an operand of `Add`/`Sub`/`Mul`/`Div` that has to
  broadcast gets an `expand` of its own; `Gemm` (`alpha = beta = 1`) becomes transposes, a `MatMul` and an `Add`; and
  `SumTo:` / `Expand:` carry their target shape. A value the rewriting added and the gradient reads is printed as a
  node of its own.

What the theorem does not cover: the text layer (names in, lines out, and the rewriting above); that `evalOp` is what
an ONNX runtime computes for these operators; floating point (the proof is over a ring); and the derivative table
itself, which is the definition of "derivative" here (`relu' = sign ∘ relu`, so 0 at the kink). Not there yet:
`Softmax`, `ReduceMean` and the normalizations (they need constants), `Conv`, pooling, and `MatMul` of rank above 2.

    cd lean && lake build Autograd onnx_autograd      # checks the proofs
    .lake/build/bin/onnx_autograd ../tests/lean-pathb/autograd/cases/mlp.txt
    ../scripts/lean-pathb-run.sh -o onnx_autograd AutogradMain.lean main                               # nfcxx build
    ../scripts/lean-pathb-run.sh -l libonnx_autograd.so AutogradMain.lean Nfcxx.Autograd.differentiateText
    ../tests/lean-pathb/autograd/run.sh               # the three builds agree on every case

The last build is a shared library for a host program (onnxsim): the host calls `leanrt_call_string` with the program
text and gets the gradient lines back (docs/notes/lean-pathb.md, "Library entry").
