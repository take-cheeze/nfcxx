# GCC's integer `_Complex` types on Path B

`_Complex int`, `_Complex unsigned char`, ... and their literals (`4i`, `4ull` with `i`, `0x1Fj`) are a GNU extension that EDG refuses
("complex integral types are not supported"). Path B compiles them in C and C++, with GCC's types, results, calling convention and mangled
names (`Ci`, `Ch`, ...).

## How

EDG's complex type (`tk_complex`) has a floating kind only. `scripts/setup-pathb.sh` adds eleven more kinds to its list (`fk_ci_*`, one for
each integer kind from `char` to `unsigned long long`), which only a complex type has (`be/nfcxx_cint.h`):

- `float_type()` of such a kind is the integer type of the parts, so `__real__`, `__imag__`, initializers and the lowered struct
  (`_Complex_int`, an array of two `int`) come out right without further changes.
- **Constants** keep each part as a 64-bit integer in the bytes of the floating value. `float_pt.c` gets the kind with every operation, so
  addition, conversion and the others work on such parts there, for the folding and for `constexpr` alike. `__real x = 1` in a constant
  evaluation is not done: such an expression is no constant.
- **Types of an operation** (`nfcxx_cint_common`): C does not promote the parts (`_Complex char + _Complex char` is a `_Complex char`) but
  promotes a real operand (`_Complex char + 1` is a `_Complex int`); C++ promotes both. With a floating operand the result is a floating
  complex type.
- **Lowering** (`be/nfcxx_cint_lower.h`, inside `lower_c99.c`): the operations are written out by parts, where those of the floating types
  call EDG's runtime.
- **Division** has GCC's steps, each of them in the type of the parts, and not the rounded exact quotient: `(7 + 9i) / (2 + 3i)` is `3 - 2i`,
  as the ratio of the divisor's parts is an integer too. Folded and computed quotients agree. A division by zero in a constant is an error.

## Differences from GCC

- `_Complex __int128` and `_Complex _BitInt(N)` are refused.
- g++ 13 gives `4000000000i` the type `_Complex int` and loses the value; here it is a `_Complex long`, as in C.
- `4i` in C++ needs a GNU standard (`-std=gnu++17`), as with GCC; `nfcxx` compiles for `c++23` without `-std`.
- A complex value, of any kind, cannot be thrown (no type information for it).

## Found on the way

`a op= b` in C++ with complex operands of different kinds (`_Complex float += _Complex double`) took the bytes of `a` for a value of the
common type, and those of the result for one of `a`'s, without a conversion: `add_lowered_cast_if_necessary` lowered its casts in C only.
The constant evaluation had the same fault, and `~x` had no real part there.

## Tests

`tests/pathb-cint/run.sh`: programs compared with the output of gcc and g++ at `-O0` to `-O2`, calls between objects of gcc and ours in both
directions, and the refusals of `refused.txt`. Reductions are in `tests/pathb-omp/cintred.c`.
