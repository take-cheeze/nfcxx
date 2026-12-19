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
parameters are in the function's `(params ...)`, where the next step, generating the binders from the IR, will read them. Not
done yet: that, the AnTT semantics of the IR to state `requires -> run f ... -> ensures` against, and the proofs. The Lean checker
keeps an unknown top-level form as it is (`Top.other`); I have not run it on a module with a contract form.

## Tests

`tests/antt/run.sh` (step 5): samples in C++, Ruby and Haskell (`tests/antt/contracts/sample.*`) are accepted, an ill-typed clause
(`bad.cpp`) is refused at its own line, and a clause before any `fn` and an unclosed brace are refused by the script. Step 6 (with `build/pathb`, `scripts/setup-pathb.sh`):
`tests/antt/contracts/clamp.cpp` lowers with the contracts bound to `_Z5clampjjj` and `_Z5twicej`, a contract with no body is reported,
and without the variable the IR is unchanged.
