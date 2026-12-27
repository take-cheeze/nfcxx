# Path B: GNU vector types and x86 intrinsics

GNU vector types (`__attribute__((vector_size(N)))`, `__m128i`, `__m256d`, ...) used to be a gap in Path B: a
function that used one was refused, and its whole file went to the gcc backend (`exit 3` from `scripts/pathb-cc.rb`). A
file that mixes the two backends also mixes their exception runtimes, so dn2cpp's StringCore and DateTimeOps samples
failed whenever an exception crossed from gcc-compiled code into Path B code. Highway, and every user of `<immintrin.h>`,
hit the same gap.

## Representation

A vector is an N-byte memory object, like `long double`, `__int128` and `_Float128`
(`be/nfcxx_ir.c` `ir_is_vec`, part of `ir_is_obj16` and `ir_is_memval`):

- its IR type is `(array N unsigned_char)`, and its value is the object's address;
- copies, loads, stores, initializers (constant aggregates, `(zero ...)` for the rest) and same-size bit casts are plain
  memory operations;
- by-value parameters and results use the type `(struct "__nfcxx_vecN")`. That type's `(abi-type ...)` line classes
  it as memory between Path B routines. A call to a routine outside the unit whose signature has a vector would need the
  SSE class, so it stays a gap (`ir_sig_has_vec`).
- a class of at most 16 bytes with a vector in it goes in memory likewise (`ir_is_vec_agg`), with the same gap for a routine
  defined elsewhere;
- QBE aligns objects to at most 16 bytes, so the ABI type of a 32- or 64-byte vector says 16, and the helpers read
  vectors through `aligned(1)` typedefs: GCC never uses an aligned 32-byte load on a Path B object.

## Operations: helpers compiled by GNU C++

Every other operation is a call of a small helper, compiled by the host's GNU C++ (`c++`). This covers arithmetic,
comparisons, `?:`, the `__builtin_shuffle` builtins, `__builtin_convertvector`, and every `__builtin_ia32_*` builtin
or builtin with a vector operand. The back end does not need to know any instruction: GCC already does.

- `be/nfcxx_ir.c` (`ir_vh_call`) writes one line per helper to the file named by `NFCXX_IR_VEC_HELPERS`. The line
  holds the helper's name, the enclosing routine's `target` attribute strings, the prototype and the body. A vector
  operand is passed as `const T *`. A vector result is written through a destination pointer, and a scalar result is
  returned.
- The name is `__nfcxx_vh_<FNV-1a of the line>`, so equal helpers in different files are one symbol. Helpers are
  `weak` and `visibility("hidden")`, and carry `target(...)`, so an AVX2 helper is only called from an AVX2 function.
  The unit's own instruction sets (`-mavx`) are in that list before the function's: they are looked up once, at the end of the front end.
- `scripts/pathb-vec-helpers.rb` builds the helpers into one object (`-x c++ -std=gnu++17 -O2 -fPIC
  -flax-vector-conversions -fno-exceptions`). `scripts/pathb-cc.rb` joins it to the QBE object with `ld -r`.
- Immediates: a constant argument of a builtin is written into the body (`(int)27`). When an intrinsic's immediate is
  only known at run time (a parameter of a non-inlined function), GCC says "the last argument must be an 8-bit
  immediate". The builder reads that message and regenerates the helper as a `switch` over every value of the named
  argument, up to 4096 cases, then compiles again (at most 8 rounds). Any other compile error is a gap: the file goes to
  the gcc backend, with the reason in the warning.

## Front-end fix

EDG's constexpr interpreter holds a vector as one value per element, so it folded a cast between element types,
`(v2di)(v16qu){10, 1}`, element by element in a declaration's initializer. The cast now goes through the target bytes,
as `__builtin_bit_cast` does, and `__builtin_bit_cast` accepts vectors (`3rd/edg`, interpret.c, GH #10).

## Tests

- `tests/cases/vector_ops.cpp`: generic vectors, portable, with an IR golden.
- `tests/cases/qbe_vector_intrinsics.cpp`: SSE2 and AVX2 intrinsics, x86 only. It has no IR golden, because the
  helpers' bodies come from the host's `<immintrin.h>`.
