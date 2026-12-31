# C++ functions as Lean definitions (`scripts/cpp-to-lean.rb`)

The same idea as [mrustc-lean.md](mrustc-lean.md), for C++: each function becomes a pure Lean definition to prove
things about. The input is Path B's IR (`pathb-dump --ir`, [pathb-stage2.md](pathb-stage2.md)).

```sh
scripts/setup-pathb.sh
scripts/cpp-to-lean.rb prog.cpp -o Prog.lean
(cd lean && lake build RustModel && lake env lean ../Prog.lean)
tests/cpp-lean/run.sh
```

A function `int f(int a, int &b)` is `def f (a : Int32) (b : Int32) : Cxx.Result (Int32 × Int32)`: the result, then
the last value of each reference parameter it writes.

## Undefined behaviour

`Cxx.Result` ([lean/RustModel/Cxx.lean](../../lean/RustModel/Cxx.lean)) is a value, a failure or divergence. So a
theorem `Rust.Holds (f x) P` says that the call ends without any of these:

| In C++ | In Lean |
|---|---|
| signed `+ - *`, `++`, unary `-` that overflows | `.overflow` |
| `/` or `%` by zero; `MIN / -1`, `MIN % -1` | `.divByZero`, `.divOverflow` |
| a shift amount below zero or not below the width | `.undefined` |
| `__builtin_unreachable`; the end of a non-void function reached | `.undefined` |

nfcxx compiles signed overflow as wrapping; the translator asks the front end for the checked operations
(`NFCXX_IR_OVERFLOW=trap`), so the definitions follow C++, not nfcxx's choice. Arithmetic on `char` and `short` is
done in `int` and converted back, which is defined. A read of a variable that may have no value yet is not modelled:
the function is left out.

`progress` steps through a definition, with specifications for the checked operations (`Cxx.add_spec` and the rest)
and for division.

## The subset

- integers and `bool`; locals; `if`, the loops, `switch`, `break`, `continue`, `?:`, `&&`, `||`
- calls of translated functions, and a function calling itself
- references: a local reference is another name for its object; a reference parameter is a value passed in and,
  when written, returned

Left out, with a comment saying why: pointers, arrays, structs, classes, globals, floating point, exceptions,
indirect and library calls, mutual recursion, a reference chosen at run time, and any caller of those.

**References are taken to be distinct.** C++ lets two reference parameters name one object; the definition of such a
function is for calls where they do not. A call inside the translated program that passes one variable twice is left
out, and a theorem says nothing about a caller outside it that does.

## What is trusted

The EDG front end, the IR writer (`be/nfcxx_ir.c`) and this translator. What runs is what the back end makes of the
IR, not the Lean definition. `tests/cpp-lean` compares the two on the calls of each case, against the host compiler.
