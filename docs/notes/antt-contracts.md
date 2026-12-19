# Contracts in magic comments (`scripts/antt-contracts.rb`)

[Rattle](https://github.com/anthropics/rattle/tree/main/rattle) (the verified Rust-like language that AnTT was written for) puts
`requires { P }` and `ensures { Q }` clauses, in AnTT, after a function's signature. This is the same clause syntax for the
languages nfcxx takes, written in magic comments so that the compiler for the language never sees it: a comment opener followed
by `@`. The script reads the clauses from any input and has AnTT (`docs/notes/antt.md`) check them.

    //@ from std.Nat use ℕ, ◌≤◌
    //@ fn clamp (lo hi x : ℕ) : ℕ
    //@ requires { lo ≤ hi }
    //@ ensures { lo ≤ result }
    //@ ensures { result ≤ hi }
    unsigned clamp(unsigned lo, unsigned hi, unsigned x) { ... }

    ruby scripts/antt-contracts.rb --check FILE...    # needs build/antt (scripts/setup-antt.sh); exit 0 accepted, 1 refused
    ruby scripts/antt-contracts.rb --out=DIR FILE...  # write the AnTT project (DIR/src/Contract*.antt), no check

## The syntax

- **Markers by language** (from the extension; `--marker=PREFIX` overrides it): `//@` and `/*@ ... */` for C, C++, Cpp2, Go,
  JS, TS, Rust, Swift, Java, C#, CUDA; `#@` for Ruby, Python, shell, Perl, R, Julia; `--@` and `{-@ ... @-}` for Haskell, Lua,
  SQL. The marker follows the opener at once (`//@`, not `// @`), so an ordinary comment is never read as a contract.
- `from M use a, b` / `use M`: AnTT import lines, copied to the top of the generated module.
- `fn NAME (x y : T) (z : U) [: RESULT]`: a contract's name and the AnTT types of the function's parameters and result. The types
  are written here, in AnTT: no C++ type is translated. `NAME` is any AnTT name; it need not be the function's own.
- `requires { P }`, `ensures { Q }`: any number of each, the term over several lines if you like (braces inside the term, as in
  `f {x = e}`, nest). `result` is the return value in `ensures`, and only if the `fn` line has `: RESULT`. Rattle's resource
  names (`requires io { ... }`) and `always` are not read.

## What it makes

For each `fn` the module `ContractFileExt` gets `NAME_requires_N : (x : T) → Type 0` and `NAME_ensures_N : (x : T) → (result : R) →
Type 0`, one per clause, each defined by its term. `antt check` then says whether each clause is a proposition over those
parameters; an error comes back at the source file and line of the clause (`tests/antt/contracts/bad.cpp:7:3`; the column is the
generated file's).

**What this does not do.** The function's body is not read, so nothing says the code keeps its contract. The clauses are stated
and typed. Rattle goes on from there (its compiler turns the body into proof obligations, discharges the routine ones and leaves a
tactic or a handwritten proof the rest); here the definitions are what a later step, a proof by hand against a model of the
function in AnTT or a translation of the body, would be stated over. Nor are the clauses compiled to run-time checks.

## One lowering: the contract in the IR

`scripts/antt-contracts.rb --ir=FILE SRC...` writes the contracts as one IR form per line, and the Path B lowering carries them
into the module:

    ruby scripts/antt-contracts.rb --ir=c.ir clamp.cpp
    NFCXX_IR_CONTRACTS=c.ir ruby scripts/pathb-dump.rb --ir clamp.cpp     # ... (function "_Z5clampjjj" ...) ...
                                                                          # (contract "_Z5clampjjj" (at "clamp.cpp" 6) (name "clamp") ...)

The form is `(contract "SYMBOL" (at "FILE" LINE) (name ...) (params ...) [(result ...)] [(uses ...)] (requires "TERM")* (ensures
"TERM")*` (`docs/notes/pathb-stage2.md`). `at` is the last line of the contract's magic comments, and the back end
(`ir_contracts` in `be/nfcxx_ir.c`) binds it to the routine with a body whose declaration is on the nearest line below it, in a
file of that name: SYMBOL is that routine's own symbol, so there is no guessing of a mangled name from the `fn` line. A contract
with no function defined below it is reported in the IR, `(unsupported contract N: no function is defined below FILE:LINE)`.
Terms are strings of AnTT text, with the IR's escapes (`\NNN` octal per UTF-8 byte); the lowering does not read them. Without
the variable the IR is the same as before (`tests/pathb-ir/run.sh`: 118 checks, no diff).

So the body (`function`) and the contract (`contract`) travel in one file, and a consumer needs nothing else: the types of the
parameters are in the function's `(params ...)`, where the next step, generating the binders from the IR, will read them. The Lean checker keeps an unknown top-level form as it is (`Top.other`); I have not run it on a module with a contract form.

## From the IR to a statement and a proof

`scripts/antt-ir.rb FILE.ir` reads the IR (with its `(contract ...)` forms) and writes AnTT:

- **The function** as a term of `Func` (`antt/src/Ir.antt`): its parameter types come from the IR's own `(params ...)`, not from the
  contract (the contract's binders only name them, and the count must agree), and its statements are the IR's. A function with
  a form outside the subset is refused with the form, never skipped: signed or wider-than-64 or pointer parameters, floats, calls,
  aggregates, `switch`, `goto`, exceptions. The subset is the unsigned integers and `bool`, registers and slots, `let`/`set`/
  `store`/`load`, `wadd`/`wsub`/`wmul`, `eq`/`ne`/`lt.u`/`le.u`, `if`, `loop` with `break` and `continue`, `return` and `trap`.
- **The clauses** as `NAME_requires_N` and `NAME_ensures_N`, over the parameters.
- **The statement** `NAME_spec`: for all arguments below `2 ^ bits` of their types that meet the requires, if `run FUEL NAME_fn args`
  returns `r`, the ensures hold of the arguments and `r`. This is partial correctness against the semantics of `Ir.antt` (`--fuel=N`,
  default 100: one unit per statement along a path, one per round of a loop). A run that does not finish in the fuel is no case, so
  a proof file carries samples that do (`*_sample`).

A proof is a hand-written term of `NAME_spec` (`tests/antt/contracts/ClampProof.antt`, `TwiceProof.antt`, `SumLoopProof.antt`):

    ruby scripts/antt-ir.rb --check --recheck=nfcxx.ClampProof.clamp_proved --proof=ClampProof.antt clamp.ir

`--check` copies `antt/` to a scratch project with the generated module `GenClamp` (named from the source file) and the proofs
beside it, and runs `antt check`; `--recheck` has the slow kernel (`antt-core`) recheck the named theorems and report their axioms.

**What is proved.** `clamp`, `unsigned clamp(unsigned lo, unsigned hi, unsigned x)`, with `//@ requires { lo ≤ hi }` and
`//@ ensures { lo ≤ result }`, for every 32-bit `lo`, `hi`, `x`; and `unsigned twice(unsigned n) { return n * 2; }` returns
`(2 * n) % 2 ^ 32`. The proof of `clamp` reads the run at symbolic arguments back: a branch computes both arms, each followed by the
rest of the statements, to a `cond` tree on the two comparisons (`exec` in `Ir.antt`), `Key` takes the tree apart by cases on the
two tests, and `omega` does the order facts from what a test means (`ltB_true`, `ltB_false`). A contract that is false of the IR
(`ensures { result ≤ lo }`) is refused at the proof, and a function outside the subset is refused by `antt-ir.rb`.
`SumLoopProof.antt` runs a loop (`for (i = 1; i < 11; i++) sum += i`, hand-written IR) to 55 by `refl`.

**What the semantics is.** `antt/src/Ir.antt` follows `lean/NfcxxIR/Semantics.lean` where the two overlap: values are the bits of
their type (reduced where they are made), an unset register or slot is stuck and never read as 0, a run is bounded by fuel. It
is not the Lean semantics ported whole: no pointers, aggregates, floats, calls, checked operators or signed values, and no `switch`
or `goto`. It is compared with the Lean one on runs (`tests/antt/lean_diff.rb`): the IR of `clamp`, `twice`, `max3`, `mul3` and `sum5` is run by `nfcxx_ir run` through a `main` that calls it with chosen
arguments, and the same runs are stated in AnTT with the values Lean gave and proved by `refl`: 27 runs, among them wrapping (`twice` of 2^31) and loops, agree.
That is a test of runs, not a proof that the two semantics are the same.

**What it trusts.** The C++ to IR translation and the IR to machine code step, as the Lean side does; the elaborator of AnTT; and
AnTT's native numbers (`Prim.Native.Nat`): `antt-core` reports how many items took an answer from native code (63 for `clamp_proved`),
and those are believed, not rechecked.

## One command: `scripts/antt-verify.rb`

The proofs are wired to the original source: the C++ file names its proof modules in magic comments (`//@ proof ClampProof.antt`, a
path relative to the source), and one command takes it from there.

    ruby scripts/antt-verify.rb tests/antt/contracts/clamp.cpp
      slow kernel: ClampProof.clamp_proved: it rests on 283 other items; ...; axioms: none
      antt-verify: clamp: proved
      antt-verify: tests/antt/contracts/clamp.cpp: verified: 2 contract(s), fuel 100

It reads the contracts (`antt-contracts.rb --ir`), lowers the unit to the IR with them (`pathb-dump.rb --ir` under
`NFCXX_IR_CONTRACTS`), has `antt-ir.rb` write each function and statement and check the named proofs, and has the slow kernel recheck
every `NAME_proved`. The verdict is "verified" only when every contract is bound to a function that the IR subset holds, and each has
a theorem `pub NAME_proved : NAME_spec` in a proof module; a contract with no function below it, or with no theorem, is refused by
name (`--allow-unproved` lists the missing theorems and only types the statements). Needs `build/antt` and `build/pathb`.

## Verification conditions (`antt/src/Hoare.antt`)

`wp k p Q s` is the verification condition of a loop-free program `p`, run from the state `s` with fuel `k`: the proposition that, if
it holds, every `return` of the run meets `Q`. A statement that reads a value asks for the rest from the new state, a branch asks for
both arms (each with the statements after it, as `exec` runs them, so a branch is a pair of implications), and `return` asks for `Q`.
`wp_sound` proves, for every fuel, that a proof of `wp` is a proof of what `exec` returns; `run_sound` carries that to `run`, which
is what `NAME_spec` is about. So a proof of a function is the proof of its `wp`, and `wp` computes: of `clamp` it is a pair of
implications for each of its two branches, and what is left at each way out is arithmetic, `omega`'s, from what the comparisons
said (`ltB_true`, `ltB_false`).

    clamp_proved lo hi x hlo hhi hx hreq r h =
      run_sound 100 clamp_fn (lo ∷ hi ∷ x ∷ []) (λ v. clamp_ensures_0 lo hi x v) r
        (λ n. omega, λ z1. (λ n2. omega, λ z2. omega (ltB_false _ _ (b2n_zero _ z1)))) h

`tests/antt/contracts/ClampProof.antt`, `TwiceProof.antt` and `Max3Proof.antt` (two branches in a row, four ways out) are written so.
The proof term still follows the shape of the branches, by hand, but it no longer depends on how the run computes: the first
version of `clamp`'s proof matched the computed `cond` tree of `exec`, and this one does not.

**Loops, through an invariant.** `wpc invs m p N B C Q s` is the general form: `N`, `B` and `C` say what a normal end, a `break` and a
`continue` must meet, `Q` a `return`, and `invs n` is the invariant of loop number `n` (the loops of a function are numbered in the
order of the source, `loopS` carries the number). For a loop the condition asks for the invariant at the start, and that the body,
from any state that has it, ends by `break` in a state from which the statements after the loop meet the contract, or normally or by
`continue` in a state from which the step ends normally in the invariant: the usual rule for partial correctness. `wp_sound` is
proved for it too, by induction on the fuel (the loop calls itself at the fuel that is left), and `run_sound_inv invs` carries it
to `run`. `wp` and `run_sound` are the loop-free case (`invs` empty: a loop in them asks for ⊥).

    mul3_proved n hn hreq r h =
      run_sound_inv (mul3_invs n) 100 mul3_fn (n ∷ []) (λ v. mul3_ensures_0 n v) r
        ( (0, 0, refl, (omega, refl))                                -- the invariant holds at the start
        , λ s' inv. rw (st_slots s' _ inv.2)                         -- from any state with it, the slots are known
            ( λ nn. ((inv.0 + 3) % 2 ^ 32, (inv.1 + 1) % 2 ^ 32, fun_ext (λ j. grind_qf), (omega (..), omega (..)))  -- the body keeps it
            , λ zz. omega (ltB_false _ _ (b2n_zero _ zz)) ) ) h     -- `break`: not (i < n), so s = 3 * n

**The invariant is a magic comment**, inside the function above its loop, and `antt-ir.rb` generates `NAME_inv_K` and `NAME_invs` from it:

    unsigned mul3(unsigned n) {
      unsigned s = 0;
      //@ invariant { (i ≤ n) × (s ≡ 3 * i) }
      for (unsigned i = 0; i < n; i++) s += 3;
      return s;
    }

The clause is an AnTT term over the names of the source: an argument is the argument (its slot holds it reduced to its type, and the loop
is taken not to write it), a local that the clause names is the value that its slot holds, and a local that it does not name is a cell
that may be set or not (`(c_t : Option ℕ)`). The generated invariant is `(s : ℕ) × (i : ℕ) × (st.slots ≡ ...) × (clause)`: the values,
the slots of the state (all of them, in the order of the IR's `(slot ...)` lines), and the clause. The nth clause of a function is the nth
loop's (in source order, as the IR numbers them), and a function with some clauses has one for each loop; a function with none is proved by
running it. `antt-ir.rb` takes a clause that sits between the lines of the contract and the function as part of the contract (`at` is where the
contract ends, so a clause inside the body does not move it).

`tests/antt/contracts/Mul3Proof.antt` is that, for `requires n ≤ 1000` and `ensures result ≡ 3 * n`, and `Sum5Proof.antt` for two accumulators
and a local `t` that the clause does not name (its cell is `some i`, written by the loop). Both are verified from the C++ source by
`antt-verify.rb` and rechecked by the slow kernel. A wrong invariant (`s ≡ 3 * i + 1`), a false contract (`result ≡ 4 * n`) and an extra
clause are refused.

What is by hand: the proof term follows the branches and the loop (a pair for each, the facts of each way out for `omega`), and the
witnesses of the new state (the values the body writes). What is not: the equation of the new state with the invariant's, which is a case
split on which slot is read (`fun_ext (λ j. grind_qf)`, for any number of slots), and the rewriting of the state (`st_slots`).

`Safe`-style promises are partial correctness: a run that traps or gives up promises nothing, and the depth `m` of the condition
is a bound that a proof needs enough of (at 0 it is ⊥).

## Tests

`tests/antt/run.sh` (step 5): samples in C++, Ruby and Haskell (`tests/antt/contracts/sample.*`) are accepted, an ill-typed clause
(`bad.cpp`) is refused at its own line, and a clause before any `fn` and an unclosed brace are refused by the script. Steps 6 and 7 (with `build/pathb`, `scripts/setup-pathb.sh`; the loop in step 7 needs no harness):
`tests/antt/contracts/clamp.cpp` lowers with the contracts bound to `_Z5clampjjj` and `_Z5twicej`, a contract with no body is reported,
and without the variable the IR is unchanged. Step 7: the proofs above check, the slow kernel rechecks them with no axiom, a false
contract and a function outside the subset are refused (the first at the proof, the second with the type that is not in the subset),
and the loop runs to 55. Step 8: `antt-verify.rb` on `clamp.cpp` (both contracts verified, with the slow kernel), on `unbound.cpp` (refused, no
function below the contract), and on a copy without the `proof` lines (refused, naming `clamp` and `twice`). Step 9: `max3.cpp` verified, and refused with a false contract. Step 10: `mul3.cpp` (a loop, through the invariant of its source) verified; a wrong invariant and a false contract refused. Step 11: `sum5.cpp` (two accumulators and a cell the invariant does not name) verified; a proof by invariant of a loop with no clause, and two clauses for one loop, refused.
