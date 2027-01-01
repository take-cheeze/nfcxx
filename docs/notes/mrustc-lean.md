# Rust functions as Lean definitions

`scripts/mrustc-to-lean.rb` writes the functions of a Rust program as pure Lean definitions, so that a property of
the Rust code can be stated and proved in Lean about a definition nobody transcribed by hand. The idea is that of
[Aeneas](https://github.com/AeneasVerif/aeneas): a program the borrow checker accepts has no aliasing that matters,
so a `&mut` can be compiled away into values passed in and handed back. Here the input is mrustc's monomorphised MIR
and the borrow checker is nfcxx's own ([mrustc-borrowck.md](mrustc-borrowck.md)). What the dump holds is in
[mrustc-mir-format.md](mrustc-mir-format.md).

```sh
scripts/mrustc-to-lean.rb prog.rs -o Prog.lean [--namespace Prog]   # 0 written, 1 borrow error, 3 refused, 4 tool failure
scripts/mrustc-to-lean.rb --mir prog.mir                            # a dump that was checked already
tests/mrustc-lean/run.sh                                            # needs scripts/setup-mrustc.sh and Lean
tests/mrustc-lean/loans.sh                                          # the second check, on the borrow cases
```

## What is written

- **A function** `fn f(a: T, r: &mut U, s: &V) -> R` is `def f (arg0 : T) (arg1 : U) (arg2 : V) : Rust.Result (R × U)`:
  a reference parameter is the value it points to, and the last value of each `&mut` parameter comes back after
  the result, in parameter order. `Rust.Result` ([lean/RustModel](../../lean/RustModel/Basic.lean)) is a value, a
  panic (`explicit`, `divByZero`, `divOverflow`) or a run that does not end: `ExceptT Panic Option`, so
  `partial_fixpoint` works for it. Generated files import `RustModel` and are checked with `lake env lean`.
- **Types**: the integers are Lean's fixed-width ones (`u32` is `UInt32`, `i64` is `Int64`, `usize` is `USize`),
  `bool` is `Bool`, tuples are products, and a struct of the program is a `structure` with the Rust field names
  (read from mrustc's HIR dump; `f0`, `f1`, ... without it).
- **Arithmetic** wraps, as mrustc compiles it (it emits no overflow checks: the semantics of a release build of
  rustc, not of a debug build). `/` and `%` panic for a zero divisor and for `MIN / -1`. `as` between integers
  is the conversion of the same name in Lean (`x.toUInt64`, `x.toInt32.toUInt32`).
- **Control flow**: a block of the MIR that is entered from one place is written inline. One that is entered from
  several (the end of an `if`, a loop header) is a definition of its own, `f.joinN` or `f.loopN`, over the locals
  that are live there. A loop is a recursive definition by `partial_fixpoint`, which needs no termination proof and
  still gives the equation `f.loopN = body` to reason with; nested loops are a `mutual` block.
- **References inside a function**: a reference local that is assigned once (`&mut x.f`, a reborrow `&mut *r`, a
  copy of another reference) is the place it points to. A call `g(&mut p.a, &mut p.b)` reads the two places,
  calls `g` on the values, and writes the two values `g` hands back. That is only right because the borrow checker
  has shown the two places to be disjoint and untouched while the references live: the translator runs
  `scripts/mrustc-borrowck.rb` first and writes nothing for a program it does not accept.
- **Calls** of the program's own functions that were translated, `wrapping_add`/`wrapping_sub`/`wrapping_mul`, unsigned
  `saturating_add`/`saturating_sub`, and the panic functions of `core` (`Rust.fail .explicit`).

## Functions that return a reference

A returned `&T` is a copy of the value. A returned `&mut T` is the value and a **backward function**, as in Aeneas:
given the reference's last value, it says what the `&mut` parameters are once the borrow ends.

```lean
def choose (c : Bool) (x y : Int32) : Rust.Result (Int32 × (Int32 → Int32 × Int32))
--  choose true x y = (x, fun v => (v, y))
```

A caller keeps the value in the reference's local and applies the backward function when it next touches one of the
places the borrow came from, or when it returns; borrows of a borrow are given back innermost first. A backward
function can itself apply others (`either` in `tests/mrustc-lean/cases/borrows.rs`). The borrow is taken to come
from every reference argument of the call, so the second check refuses any use of any of them while the reference is
in use, which is stricter than Rust's lifetimes.

Where a reference points then depends on the path, so a function that returns a reference, or calls one that
returns one, is written out path by path: a reference may be assigned in more than one place there, blocks after a
join are repeated, and such a function with a loop, or with too many paths, is left out. Also left out: a `&mut`
result with no `&mut` parameter, a `&` result from a function with `&mut` parameters, and a reference result that is
stored anywhere but a local.

## What is left out

A function outside this is left out with a comment that says why (`-- not translated: pick (...)`), and so is each
function that calls it. Outside for now: a reference inside a value, a reference that is assigned more than once
(except as above), enums and `match`, arrays, slices and indexing,
shifts, closures, traits, recursion between functions, anything of the standard library but the calls above. `main`
is usually left out (`println!`).

## Proofs

`Rust.Holds m P` says that `m` returns, without panicking, a value that satisfies `P`. The `progress` tactic takes
one step through a goal `Rust.Holds body P`: it reduces `let`s, splits an `if` or `match`, and for a call applies a
local hypothesis or a theorem tagged `@[rust_spec]`, then continues with the value the specification gives. What the
specification needs and no hypothesis gives is left as goals. A specification proved for one translated function is
what `progress` uses at its callers (`refs.proof.lean`, `twice_spec`).

A loop's definition needs no termination argument; a proof about it gives one. `gcd_loop` in `misc.proof.lean` is by
strong induction on the second value, and shows both that the loop ends and that it computes `Nat.gcd`.

`tests/mrustc-lean/cases/sum.rs` has a loop that adds 1 to n; `sum.proof.lean` proves about the translation

```lean
theorem sum_to_spec (n : UInt32) : sum_to n = Rust.ok (UInt32.ofNat (n.toNat * (n.toNat + 1) / 2))
```

so the function always returns, with n (n + 1) / 2 modulo 2^32.

## The second check

Treating a reference local as the place it points to is right only if nothing else gets at that place while the
reference is still to be used. `scripts/pathb-borrowck.rb` shows that, and the translator checks it again itself
(`scripts/mrustc-lean-loans.rb`), without the checker's analysis: from the liveness of the reference locals, a write
of a borrowed place, a read of one borrowed `&mut`, a move or an end of storage of it, or two overlapping arguments of
a call with one of them `&mut`, leaves the function out. It is stricter than a borrow checker and covers only what the
translator handles. `tests/mrustc-lean/loans.sh` runs the translator on the MIR of every borrow-checking case with no
checker in front: none of the rejected programs comes out whole, and the accepted ones inside the subset do. Where the
two disagree, one of them is wrong.

## What is trusted

The translator is not proved: the theorems are about the Lean definitions, and the definitions are the Rust
functions only as far as `scripts/mrustc-to-lean.rb`, mrustc's MIR and the borrow checker are right. The test
holds them to the compiled program: the `#eval` lines of each proof file must print what the Rust program prints
when built by `scripts/mrustc-monomir.sh`. A proof file may use nothing but Lean's own three axioms.
