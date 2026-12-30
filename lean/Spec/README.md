# lean/Spec: the locked statements

A proof that Lean accepts shows that a statement holds, not that it is the statement that was meant. A hypothesis added
so that a proof goes through, or one that nothing can satisfy, leaves the build green and the theorem empty. Unute, a
verified WebAssembly compiler (arXiv 2612.42643), reports exactly that from proofs written by agents: 100 000 lines that
checked, under a top-level theorem with a premise false for every compiled module. Its remedy is to keep the statements
apart from the proofs, where a change to one is seen. This directory is that for `lean/`.

- `theorems.txt`: the theorems that code is trusted for, by full name: the ones `lean/README.md` and the notes cite.
- `statements.txt`: for each, the statement as Lean prints it (full names), the axioms its proof rests on, and a hash
  of the statement printed with nothing implicit (universes, implicit arguments, instances), which catches a change the
  readable form hides.
- `Witness.lean`: the hypotheses that no run-time check establishes are met by something (below).

`tests/lean/statements/run.sh` prints the statements from the built libraries (`tests/lean/statements/Dump.lean`) and
compares. It fails when a statement differs, when a name is no longer a theorem (an `axiom`, an `opaque`, a
definition, or gone), and when a proof rests on anything but `propext`, `Classical.choice` and `Quot.sound` (`sorry`
is the axiom `sorryAx`). The `lean` workflow runs it.

## When it fails

A proof changed and the statement did not: nothing to do, the file is the same. The statement changed:

- by accident, or to get a proof through: put the statement back. If it cannot be proved as it stands, that is a
  finding; a counterexample checked by Lean says which hypothesis is missing.
- on purpose: `tests/lean/statements/run.sh --update`, and read the diff of `statements.txt` as the change it is. Each
  added hypothesis is something the callers of the compiled code now have to establish.

## What it does not lock

The definitions a statement is about. `backward_correct` says that `grad` is the transpose of `runT`; changing `tanOp`
(the table of derivatives) changes what the theorem means without changing a character of it. Those definitions are the
specification, listed with each theorem in `lean/README.md` under what it does not cover, and are reviewed as code. The
hash is 64 bits of Lean's own string hash under the pinned toolchain: it guards against a change that goes unseen, not
against one made to deceive.

## Hypotheses

A theorem whose hypotheses cannot hold is true of nothing. The hypotheses in `statements.txt` are of two kinds.

- A check the compiled code runs before it answers: `wfProg shp ops nin = true`, `valid src tgt = true`,
  `lower h w ops = some ns`, `divide p q = some r`. The code answers only when it holds, so the theorem applies to
  every answer.
- An assumption about the setting: the ring `R` and the functions `F` of `backward_correct`. `Witness.lean` gives the
  integers as a ring, a choice of `F`, and a program that passes `wfProg`, and states the theorem's conclusion about
  them with no hypothesis left.

That a hypothesis can be met does not make it reasonable: `backward_correct` is over a ring, and floating point is not
one. That is in `lean/README.md`, and is a judgement no check makes.

## Seeded bugs (`tests/lean/mutants`)

Does a wrong definition get caught, and by what? `tests/lean/mutants/run.py` makes one wrong edit at a time
(`mutants.py`: 44 of them, the kind of slip a change makes, such as a swapped operand, a dropped check or a wrong
default), rebuilds, and records what notices: a proof that no longer goes through, a locked statement that differs,
a reader or an emitter that no longer agrees with the instructions when both are run, an answer of the suites that differs, or nothing. Unute did
this with the fixed bugs of wasm2c; of its 11, the proofs refuted 7 and three were not caught, each one a limit of
its theorems.

As of 2026-12-29:

| Where | Mutants | Caught by |
|---|---|---|
| Proved definitions: `NfcxxIR/{Semantics,Poly,JitInt}`, `Autograd/Graph`, `Arith/{Poly,Requant,Accum,View}`, `Vision/Lower` | 16 | the proof, all 16 |
| The readers of ONNX nodes: `Autograd/{Onnx,Text}` | 14 | the caller's nodes run against the program (below), 13; the proved shape check refuses the program of the other one, which the written answers notice |
| The emitter of ONNX nodes: `Autograd/Emit` | 12 | the nodes run against the proved gradient (below), all 12 |
| Other text layers: `Arith/Text`, `Vision/Text` | 2 | the suites' written answers, both |

"The proof" here means that lake stops building, which is weaker than Unute's count (a proof in the prover that the
theorem is false for the mutant): a proof script can break for a reason that has nothing to do with the bug.

The first run left three of the six text-layer mutants uncaught, and showed that a fourth was caught by luck:

- `Gemm`'s `transB` read from `transA`, and `keepdims` defaulting to 0: no case of `tests/lean-pathb/autograd/cases`
  gave an ONNX node an attribute at all. Two cases do now (`onnx_gemm_transb`, `onnx_reducemean_keepdims_default`).
- `hflip` read as `vflip`: the one case with `hflip` ran `hflip, vflip, hflip`, which is `vflip` either way.
  `tests/lean-pathb/vision/cases.txt` has each alone now. (The comparison with ffmpeg in `check.py` was not run here.)
- The arith and vision suites compared nfcxx's build with Lean's build of the same sources, so a wrong text layer
  changed both alike. Both now also compare Lean's build with answers written down (`cases.want`).

## The two ends against the proved middle (`lean/AutogradCheck.lean`)

Unute's printer of C is outside its proof, so the compiler parses what the printer wrote and refuses an answer that
is not the syntax tree it printed. Here both ends of the autograd are outside: `backward_correct` is about a list of
instructions, onnxsim hands over ONNX nodes (`Autograd/Onnx.lean` and `Text.lean` make the instructions of them) and
gets ONNX nodes back (`Autograd/Emit.lean` writes them from the instructions). Comparing text does not work at either
end. A `Conv` is a read through the table of its windows, a reshape and a product; `sign` is written as two
comparisons; a broadcast is a product with ones, or nothing at all when its reader broadcasts by itself; what no
wanted gradient reads is not written.

So both ends are run (`onnx_autograd_check`, `tests/lean-pathb/autograd/nodes.sh`, in the `lean` workflow). The
inputs and the seed get integer entries, and the forward program and the instructions of `backward` are run by
`evalOp`. Then:

- The way in. Each node of the caller is run as ONNX defines its operator (an evaluator of 50 operators that knows
  nothing of the instructions), on the program's own values of its operands, and must give the program's value of
  that name.
- The way out. The emitted lines are run by ONNX's rules for the nodes the emitter uses, and every `grad` line must
  name a tensor equal to the adjoint of the proved run.

Integers are exact. The functions the theorem leaves open are the same arbitrary integer functions on every side,
`a / b` is `a * recip b`, and a size only known at run time is given a number. Two places need a convention because
the readers use real arithmetic the integers do not have: `exp` is 1 at 0 (`Elu` is read through `exp (-relu (-x))`),
and `Max`/`Min` are compared as the program's constant for 0.5 times twice the extreme (they are read as half of
`a + b ± |a - b|`).

What it is not:

- A proof. One point per case; a wrong rule that agrees there passes. The seeded bugs say how much one point sees.
- In the answer's path. Unute refuses to output; here `onnx_autograd` and the library do not run the check, which
  would mean compiling both evaluators into them and running every gradient twice. It is a test on the cases.
- About the functions. That the instruction `tanh` is the hyperbolic tangent is not something the integers can say;
  the check only sees that a `Tanh` node is read as the instruction `tanh` and written back as a `Tanh` node.
- About the caller's conventions. `QuantizeLinear`, `DequantizeLinear`, `Dropout` and `Cast` have no rule in the
  evaluator: the readers take them as the identity by convention, not by ONNX's definition. A node without a rule is
  reported, and `nodes.sh` fails on one in a case that has an answer.
- About the other syntax. `node NAME OP ARG...` lines (the format of `Text.lean`, in and out) are not run; onnxsim
  uses neither. The cases written that way reach `Text.lean` only where an `onnx` case reaches the same rule.

What the seeded bugs found missing:

- Emitter, two of 12 survived the first run, both in code no case reached: a reciprocal as a node (only an
  `AveragePool` that leaves its padding out of the count has one) and the sum that undoes a broadcast with both a
  missing leading axis and an axis of size 1. Cases `onnx_avgpool_pads`, `onnx_broadcast_middle`,
  `sym_broadcast_middle`.
- Readers: no `onnx` case had a `Conv` of two spatial axes, a normalization other than `LayerNormalization`, an
  activation, an extreme, or a reshape. Eleven cases do now (`onnx_conv2d`, `onnx_conv_groups`, `onnx_pools`,
  `onnx_norms`, `onnx_activations`, `onnx_extremes`, `onnx_shapes`, `onnx_reduces`, `onnx_elu`, `onnx_gemm_square`,
  `onnx_negative_indices`). The readers agreed with ONNX on all of them; no bug was found in the unchanged code.
- A reader slip that changes a shape is refused rather than answered wrongly: the caller declares every tensor's
  shape, and the proved `wfProg` runs before `backward`. `Gemm`'s `transB` read from `transA` was only refused until
  a case had a square matrix (`onnx_gemm_square`), where it gives another product of the same shape.

The harness is not in the `lean` workflow: a run rebuilds the libraries 44 times, about 20 minutes. Run it after
adding a theorem or a text-layer rule, with a mutant for the new code; a mutant that survives names the missing case.
