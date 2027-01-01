# Borrow-checked Path B IR as Lean definitions (`scripts/pathb-to-lean.rb`)

Writes the functions of a C++ or Rust program as pure Lean definitions, so that a property of the program can be
proved about a definition nobody transcribed by hand. The idea is that of
[Aeneas](https://github.com/AeneasVerif/aeneas): in a program a borrow checker accepts, references can be compiled
away into values passed in and handed back. The input is the IR [pathb-borrowck.md](pathb-borrowck.md) checks, so
one translator serves both front ends.

```sh
scripts/pathb-to-lean.rb prog.cpp -o Prog.lean        # or prog.rs; --ir prog.ir --lang c++|rust for a dump
(cd lean && lake build RustModel && lake env lean ../Prog.lean)
tests/pathb-lean/run.sh
```

It exits 1 or 3 and writes nothing when `pathb-borrowck` rejects or refuses the module. C++ needs
`scripts/setup-pathb.sh`; Rust also `scripts/setup-mrustc.sh`.

## What is written

- A function `int f(int a, int &b)` or `fn f(a: i32, b: &mut i32) -> i32` is
  `def f (a : Int32) (b : Int32) : ... (Int32 × Int32)`: the result, then the last value of each reference parameter
  it writes. The result type is `Cxx.Result` or `Rust.Result` ([lean/RustModel](../../lean/RustModel)): a value, a
  failure or divergence.
- Integers are Lean's fixed-width ones; a struct is a `structure` (Rust field names come from mrustc's HIR dump), a
  Rust tuple a product.
- A Rust enum (the checker gives only its size) is a record of the parts the program reads and writes, named by
  offset and type: `b0_uint8` is usually the tag. A function that would need two types in the same bytes is left out.
- An array of fixed size is a `Vector`. An index not known before the program runs is checked where the element's
  address is taken (`Rust.index`), and a function that keeps a reference to an element while that index changes is
  left out.
- A Rust slice is an `Array` whose size is its length, and an index into it is checked against that (`.explicit`). An
  array lent as a slice is converted, and converted back where the callee writes it. Left out: a slice of a part of an
  object, returned, in a struct or an array, or of references; a `str`. The checker refuses more: slice patterns, slices
  of arrays, indexing by a range.
- A Rust `Box` of a sized value is a record of that value (`val`). A boxed slice, a `Box<dyn ..>` and a recursive type
  are left out.
- A C++ method takes `this` as a reference parameter. A constructor returns the object it makes, and must give every
  member a value.
- Rust's drops run nothing here, so in a program with a `Drop` of its own the functions that drop a value are left
  out.
- A block of the IR entered from several places is a definition of its own, `f.joinN` or `f.loopN`; loops are
  `partial_fixpoint`, which needs no termination proof. Assignments nothing reads are removed, so the numbers count
  the blocks that are left.
- A reference kept in a field of a Rust struct is followed as a pointer variable is, and is no part of the value. A
  struct parameter's references are reference parameters of their own (`v_p` for `v.p`), which covers a closure's
  captures. Left out: such a struct returned, inside another struct or an array, or given a new reference through `&mut`.
- **Pointers** are followed, not modelled: each is a variable and a field of it, known on each path. A block entered
  with different targets is written once for each.

## Returned references

A function that returns a reference returns its value and a **backward function**, as in Aeneas: given the
reference's last value, it says what the reference parameters are once the borrow ends.

```lean
def choose (c : Bool) (x y : Int32) : Rust.Result (Int32 × (Int32 → (Int32 × Int32)))
--  choose true x y = (x, fun v => (v, y))
```

A caller applies it when what was borrowed is next touched, or on return, innermost first. The translator tracks
this on each path itself, whatever the checker allowed: a borrow of an object that is read or written after a write
through the reference gets that write first, and a reference used after its object changed under it leaves the
function out. Two borrows of one object may both be read; writing one ends the other.

## Failures

| In the source | In Lean |
|---|---|
| C++ signed `+ - *`, `++`, unary `-` that overflows | `.overflow` |
| `/` or `%` by zero; `MIN / -1`, `MIN % -1` | `.divByZero`, `.divOverflow` |
| a shift amount below zero or not below the width | `.undefined` |
| `__builtin_unreachable`; the end of a non-void C++ function | `.undefined` |
| an array index out of range | C++ `.undefined`, Rust `.explicit` |
| a Rust panic function of `core` | `.explicit` |

C++ is asked for checked operations (`NFCXX_IR_OVERFLOW=trap`), although nfcxx compiles signed overflow as
wrapping. Rust arithmetic wraps, as mrustc compiles it. `progress` steps through a definition with the
specifications of the checked operations and of division.

## What the IR only approximates (Rust)

The Rust IR is lowered to be checked, not run, and in places it says less than the program does: a `Vec` is one
element, a boxed slice or a recursive type is rewritten, a returned slice loses its length, a `str` its indexes, some library calls and intrinsics are replaced by what they
may do with references. `monomir-to-pathb.rb --abstracted` lists the functions where that happened, with the reason,
and the translator leaves them out.

The checker's IR also drops a slice's indexes. The translator therefore reads a second lowering of the dump the checker
passed (`monomir-to-pathb.rb --borrow --values`), which keeps them; that IR is not itself checked. A Rust IR given with
`--ir` is to be made that way. It writes only functions of the program's own crate, not the checker's stand-ins
for library ones, and uses only the layouts of the program's types, tuples, `Option` and `Result`. The IR needs that list beside it
(`prog.values.abstracted` for `prog.values.ir`).

## Left out

A function outside the subset is left out with the reason, and so is each function that calls it: pointers kept in
memory other than a struct's references, arithmetic on pointers, C++ pointer parameters other than `this`, globals, floating point,
unions, C++ exceptions, indirect and library calls (but `wrapping_*`, unsigned `saturating_*` and arithmetic through
references to integers), mutual recursion, and a program with too many paths to write out. Rust's `main` is usually left out (`println!`).

**References are taken to be distinct.** A call inside the program that passes one object twice and writes it is
rejected or left out; a theorem says nothing about a caller outside that does.

## What is trusted

The front ends (EDG, mrustc), their IR writers, the checker and the translator: none is proved. The list of
approximations is kept by hand, so a lowering rule added for the checker has to be added to it. What runs is what a
back end makes of the IR, not the Lean definition. `tests/pathb-lean` compares the two on C++ calls and on what the
Rust cases print, and holds proofs to Lean's own three axioms.


The checker refuses some programs with arrays before the translator sees them: C++ indexing of an array inside a
struct, and a call that passes an array to a function that indexes it with an unknown index.
