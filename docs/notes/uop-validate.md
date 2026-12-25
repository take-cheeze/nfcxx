# Translation validation of the loop optimizations (uopgen, QBE's vectorizer)

Written 2026-12-08. These are the ideas of PolCert ("End-to-End Verified Polyhedral Compilation", Li et al.,
[arXiv 2612.08368](https://arxiv.org/abs/2612.08368)) applied to nfcxx's loop transformations. PolCert treats the optimizer (Pluto)
as untrusted. Each transformation is checked by a validator, and only the validators are proved correct. A validator aligns the
optimized program's instances with the source's one to one, and checks that every dependence keeps its order (the paper's
Proposition 1). It then catches the optimizer's mistakes: PolCert found 13 miscompilations in Pluto, 7 of them in code generation.

Here that becomes four pieces:

| piece | checks | where |
|---|---|---|
| uopgen's validator | each program `scripts/uopgen` emits, against the scalar program of the same graph | `scripts/uopgen/validate.rb`, `uopgen.rb --validate` |
| the auditor | random graphs times option sets, through the validator and optionally run against the scalar program | `scripts/uopgen/fuzz.rb` |
| the Lean checker | the validator's criterion, proved: a reordering that keeps every conflicting pair in order ends in the same state | `lean/NfcxxIR/Poly.lean`, `nfcxx_ir poly` |
| QBE's vector loop check | each vector loop `qbe -V` builds: no dependence runs backwards within one vector | the fork `take-cheeze/qbe`: `vec.c` (`chkloop`), `tools/test-vecchk.sh`; not in `tools/pathb-cg`, whose loops are checked by running random ones ([pathb-cg.md](pathb-cg.md)) |

Tests: `tests/uop/validate/run.sh` (the validator and the auditor; the Lean checker too when `lean/` is built).

## uopgen's validator

uopgen (`docs/notes/uop-kernel-script.md`) tiles reductions, vectorizes the lanes with a scalar tail, double-buffers rows through
copies, stages operands in VTCM, and places intermediates in one arena by liveness. Before this change, all of that was checked by
running the programs bit for bit on test inputs, on the host and under qemu-hexagon (`tests/uop/test_hexagon.cpp`).

The validator checks the emitted C itself. It does not trust what the renderer meant to emit (idea 2 of the survey: most of Pluto's
bugs were in code generation). nfcuop's shapes are static, so every loop nest is finite, and the checks are exact enumerations;
no polyhedral library is needed. Static sizes also avoid the false rejections PolCert reports from reasoning over the reals.

**How.** `validate.rb` parses the body of `nfcuop_run`, which is a small C subset: blocks, `for`, `if`, declarations,
expressions, and the calls of `targets/hvx.rb`. It then executes the body abstractly:

- Integers (indexes, loop variables, the DMA halves) are computed exactly.
- Data is replaced by *tokens*: the identity of the values it came from.
- Every byte of memory holds the token of the value in it. At the start, an input element holds its own token (`in_0[17]`) and
  nothing else holds any.
- A load yields the tokens of the bytes it reads. An operation yields the union of its operands' tokens. A vector is 32 lanes of
  token sets, so a lane that reads the wrong row shows up.
- A store into an output or intermediate (`o0`, `tmp1`) is an *instance*: the kernel, the buffer, the element. It records the
  tokens it was computed from (its dependences) and writes its own token, `tmp1[40]`.
- `nfc_dma_start` behaves as the user DMA engine does, not as the copy shim:
  - From the start to the next `nfc_dma_wait`, the destination is in flight. Reading it, or writing to its source or
    destination, is an error.
  - The copy lands at the wait.
  - So a schedule that passes is right for the engine whatever the inputs, not only for the shim. `--dma=udma` has the same
    call sites, so it is checked the same way.
- A program with VTCM staging runs twice, with the VTCM bound and without it, because both paths are taken in practice.

The reference is the same graph rendered with no options and no vectors: scalar loops in graph order, the "source program".
The checked program is equivalent to it, up to the operations themselves, when:

1. each kernel writes each element of its output exactly once (the alignment is one to one and complete);
2. each instance read the same tokens as its counterpart. This means every flow dependence is preserved: no stale, clobbered
   or unwritten value, no wrong row, lane or copy half. A broken anti or output dependence also shows up here, as a clobbered
   token;
3. each output byte ends holding the same token (the same last writer).

**Partial sums.** `--vtcm-chunk` stages a reduction's `B` in chunks, and each chunk adds to the sum the chunk before stored. A
store that reads the value its own instance holds now resumes that instance: it counts as one write, and its dependences are
those of all its parts. Each part gets its own token, and the last part takes the instance's name at the end. So a sum
restarted, a part read by anything but the next part, or a part that resumes from an older one still fails rules 1 or 2.

Out-of-bounds accesses, reads of memory never written, and a `goto done` taken are errors too.

**What it does not check:** the operations. A `vadd` where a `vsub` belongs gives the same tokens. That is what the bit-exact runs
are for. The multiplicity of reads is not compared either (vrmpy reads `A` once per 4 `k` and once more for its correction term),
but an instance written twice, or a reduction loop too short or too long, is caught by the other checks. The validator is not
proved: it is a Ruby interpreter of a C subset, and a program outside that subset is refused (`Validate::Unsupported`), not
passed.

**Use.**

    ruby scripts/uopgen/uopgen.rb --target=hexagon --tile=4 --overlap=dma --validate graph.json   # exit 1 and the reasons on failure
    ruby scripts/uopgen/uopgen.rb ... --validate --trace=t.txt graph.json                          # also the instance traces, for Lean

A failure names the instance and what was wrong with it:

    program: kernel 0 tmp0[40] computed from the wrong values: missing in_0[10] in_0[11] in_0[12] in_0[13] ...; extra in_0[0] ...
    program: read of nfc_dma0+128 while a copy into it is under way (no wait since its start) (kernel 1)

**Bugs it catches** (`tests/uop/validate/test_validate.rb` injects each into the emitted C):

| injected bug | reported as |
|---|---|
| the double buffer reads the other half | a read while a copy into it is under way |
| no `nfc_dma_wait` | the same |
| tiling's leftover rows skipped | a copy of bytes never written; outputs not written |
| a tile row reads the row of another accumulator | instance computed from the wrong values (missing / extra tokens) |
| a reduction one iteration short | wrong values: `missing in_0[7]` |
| the vector loop runs past the end | an access outside the buffer |
| two kernels swapped (a reversed dependence) | a read of bytes never written |
| two live intermediates placed at the same arena bytes | wrong values (a clobbered token) |

**Cost.** About 45 µs per element read in Ruby. The test's `[5,8] @ [8,40]` checks in about 0.2 s. A `[16,1024] @ [1024,256]`
matmul (4M multiply-adds) would take minutes, so `--validate` is for development and tests, not for every build.

## The auditor (`fuzz.rb`)

This follows PolCert's RQ3: random graphs, each rendered with 15 option sets: tiles 2/3/4, `--prefetch`, `--overlap=dma`,
`--dma=udma`, `--vtcm=0`, `--auto`, `--vtcm-chunk` (128 and 256 bytes, so that the small graphs are chunked) and their mixes,
and `--no-vector`. Each program goes through the validator. With `--exec`,
each is also compiled with the host's `cc` and run against the scalar program on random inputs, bit for bit (differential
execution, which checks the operations too).

The graphs aim at what polyhedral optimizers get wrong:
- sizes that are not a multiple of the tile or of the 32 lanes, or smaller than them (1, 5, 31, 33, 70);
- reversed and shifted reads (`FLIP`, `SHRINK`, `PAD`, so `A[i] = A[N-1-i]`, the index-set-splitting example);
- transposed operands;
- an intermediate read by two kernels (the arena reuses bytes when it dies);
- an output that appears twice, and an output that is an input;
- int8 matmuls (vrmpy);
- reductions over either axis.

    ruby scripts/uopgen/fuzz.rb --seeds=200 --exec --keep=/tmp/failing   # a failure prints its seed and options

**Results on 2026-12-08:**
- 40 graphs and 520 programs through the validator (1.05M element reads, 47 s);
- 12 graphs and 156 programs also run with `--exec`.

No failures: uopgen's current schedules are right on everything the auditor generates. Across the 40 graphs the programs had 45
tiled kernels, 92 with DMA, 17 staged in VTCM, and 6 int8 matmuls in vrmpy.

**On 2026-12-09**, after `--vtcm-chunk` landed: 40 graphs and 600 programs with the two chunk option sets, all also run with
`--exec`, no failures. The first run flagged the chunked reductions as written 2 or 3 times, which led to the partial-sum rule
above; the programs themselves were right (bit-exact).

## The Lean checker (`lean/NfcxxIR/Poly.lean`)

The validator's criterion with its proof, for finite programs:
- A program is a list of instances, each with the locations it writes and reads.
- `valid src tgt` holds when `tgt` runs the instances of `src`, each once, and every two that conflict (one writes what the
  other reads or writes) are in the same order.
- `valid_sound`: then `exec tgt σ = exec src σ` from every state σ, for any meaning of the instances that writes only its write
  locations and computes them only from its read locations.

The proof:
1. `commute`: two independent instances commute.
2. `hoist`: an instance independent of a whole list moves in front of it.
3. Induction over the target.

It uses only `propext` and `Quot.sound` (`#print axioms`).

`uopgen.rb --validate --trace=FILE` writes the instances of the reference and of the program, and `nfcxx_ir poly FILE` runs
`valid` on them:
- An instance is a kernel's element: it writes its own location and reads its dependences' locations.
- A location is a logical one (`tmp0[40]`), so a read through a DMA copy counts as a read of what was copied.

    cd lean && lake build nfcxx_ir
    .lake/build/bin/nfcxx_ir poly t.txt
    t.txt: valid: 400 instances reordered, every conflicting pair in order

**What is proved and what is not.** The step from the traces to the final state is proved. Reading the traces out of the C (the
Ruby interpreter) is not; in PolCert, that step (extraction) is proved too. Proving it here would need a semantics of the
emitted C, or the IR, in Lean: `NfcxxIR/Semantics.lean` covers Path B's IR, not uopgen's C. Copies are not instances (they are
seen through the logical locations), so the traces of every option set are pure reorderings.

## QBE's vector loop check (the fork's `vec.c`, `chkloop`)

`qbe -V` vectorizes a loop after checking, in `findloop`, that a store and another access of its base are 0 or at least VF
elements apart. The new check runs after each loop is built. It reads only the vector loop's own instructions, not `findloop`'s
tables. Each address in the body is evaluated as `base + c*iv + k`, with `base` a temporary defined outside the loop.

The criterion is exact (a sketch):
1. For a counted loop and accesses whose lanes are elements `iv .. iv+VF-1` (`|c|*VF` = the access's bytes), take X before Y in
   the body, on one base, at least one of them a store.
2. They meet at scalar iterations `i` (X) and `i'` (Y) when `c*(i - i') = kY - kX`.
3. The vector loop runs X(i) before Y(i'), so the scalar loop must too.
4. So `1 <= (kY - kX)/c <= VF-1`, with the sign flipped for a loop that counts down, is a broken dependence.

A broken dependence stops the compilation (`die`): a wrong program is worse than none. What the check cannot decide is counted and
named with `-R`, but left alone:
- a pointer induction with accesses that come close;
- a strided window;
- bytes that meet without lining up;
- one base with two steps;
- a call in the body.

Accesses that do not move with `iv` are the vectorizer's scratch (the iota buffer) and are skipped. The run-time overlap test
between different bases is not checked, and neither are the straight-line (SLP) vectors.

On `tests/il/vec-*.ssa`, 33 loops are vectorized with `-V`: 32 are verified, and one is unverified (`s2store`, a stride-2
store). With `-Y` (AVX2) it is 34 and 33. `tools/test-vecchk.sh` builds a qbe with `VEC_FAULT`, which drops `findloop`'s distance
test, and checks that the vector check stops every loop with a dependence inside one vector (`a[i+d] = a[i]` for d = 1..3, and
`a[i] = a[i+d]` for d = -3..-1). It also checks that the regular build compiles them, by refusing to vectorize them.

## Not done

- **Extraction in Lean.** The Lean checker gets its traces from the Ruby interpreter. A proved extraction would lift affine
  `loop` nests of Path B's IR into instances, against `NfcxxIR/Semantics.lean`. That is the expensive part of PolCert (most of
  its ~80k lines of Rocq).
- **Witnesses.** PolCert's validators take a witness from the optimizer, for example the tile expressions and sizes. With static
  shapes, enumeration made them unnecessary here. A symbolic version, for dynamic shapes, would need them, and an integer
  polyhedral library.
- **The overlap test** of QBE's vectorizer, which decides at run time whether two bases may alias, and the SLP vectors.
