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
(`mutants.py`: 22 of them, the kind of slip a change makes, such as a swapped operand, a dropped check or a wrong
default), rebuilds, and records what notices: a proof that no longer goes through, a locked statement that differs, an
answer of the suites that differs, or nothing. Unute did this with the fixed bugs of wasm2c; of its 11, the proofs
refuted 7 and three were not caught, each one a limit of its theorems.

As of 2026-12-29:

| Where | Mutants | Caught by |
|---|---|---|
| Proved definitions: `NfcxxIR/{Semantics,Poly,JitInt}`, `Autograd/Graph`, `Arith/{Poly,Requant,Accum,View}`, `Vision/Lower` | 16 | the proof, all 16 |
| Text layers: `Autograd/{Text,Emit,Onnx}`, `Arith/Text`, `Vision/Text` | 6 | the suites' written answers, all 6 |

"The proof" here means that lake stops building, which is weaker than Unute's count (a proof in the prover that the
theorem is false for the mutant): a proof script can break for a reason that has nothing to do with the bug.

The first run left three of the six text-layer mutants uncaught, and showed that a fourth was caught by luck:

- `Gemm`'s `transB` read from `transA`, and `keepdims` defaulting to 0: no case of `tests/lean-pathb/autograd/cases`
  gave an ONNX node an attribute at all. Two cases do now (`onnx_gemm_transb`, `onnx_reducemean_keepdims_default`).
- `hflip` read as `vflip`: the one case with `hflip` ran `hflip, vflip, hflip`, which is `vflip` either way.
  `tests/lean-pathb/vision/cases.txt` has each alone now. (The comparison with ffmpeg in `check.py` was not run here.)
- The arith and vision suites compared nfcxx's build with Lean's build of the same sources, so a wrong text layer
  changed both alike. Both now also compare Lean's build with answers written down (`cases.want`).

The harness is not in the `lean` workflow: a run rebuilds the libraries 22 times, about 15 minutes. Run it after
adding a theorem or a text-layer rule, with a mutant for the new code; a mutant that survives names the missing case.
