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

Every other operation is a call of a small helper, compiled by the host's GNU C++ (`c++`), or, when the IL is for
another machine's Linux (`PATHB_QBE_TARGET=arm64` or `rv64`), by that machine's (`aarch64-linux-gnu-g++`,
`riscv64-linux-gnu-g++`; `scripts/pathb-cc.rb`). This covers arithmetic,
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

## Plain operations as instructions (x86-64)

A helper call for each operation costs a call and two trips through memory, where GCC has one SSE2 instruction:
scept:re's prefilter scanners ran 12 times slower on Path B than on the gcc backend (`realworld.md`). So the helpers of
the plain operations say what they compute, and `tools/pathb-cg` makes them instructions.

- `be/nfcxx_ir.c` (`ir_vh_sem`): for `+ - & | ^ ~`, unary `-`, `== !=` and, on signed lanes, `< > <= >=` on 16-byte
  vectors of integers whose operands and result have lanes of the same size, the helper's name ends in `_v16OPn`:
  `__nfcxx_vh_7e5ed41b02cb3775_v16eq1` is `==` on lanes of 1 byte. The hash before it is the old name, and the helper
  is written and linked as before: the other targets call it.
- `tools/pathb-cg/vval.cpp` (`vector_values`, x86-64 with SSE, before `promote`), in a function that has an object of 16
  bytes:
  1. the call of such a helper becomes two loads of 16 bytes, the `Vec` operation that the loop vectorizer uses, and a
     store. `!=`, `<=`, `>=` and `~` take a second instruction (`pxor` with all ones). SSE2 compares no lanes of 8
     bytes: those calls stay.
  2. Which objects hold vectors is decided next, since a structure of two words is 16 bytes too and is better left as
     two values. An object is a vector when an operation above reads or writes it, when it is an argument of any
     `__nfcxx_vh_*` helper or one of the vector's ABI type, when it is what the function returns as that type, when it is
     copied from a parameter or a call's result of that type, when the same byte is stored at all 16 places of it, or
     when it is copied from or to an object that is one. It is none when it has an access that only memory in parts
     explains (an element that is written, a load that is no half).
  3. a copy between a vector object and anything, which the IL has as two loads and two stores of 8 bytes or as a
     `blit` of 16, becomes one load and one store of 16;
  4. the same byte stored at all 16 places (`V{b, b, ..., b}`) becomes a broadcast;
  5. an object that only loads and stores of 16 bytes use, and loads of a half (`memcpy(lanes, &v, 16)` and
     `lanes[0] | lanes[1]`), has its halves taken out of the register (`movq`, `pshufd $0xee`).
  `promote` then makes each such object a value of class `X`, as it does for the scalars, and a vector that no path
  stores to is zeros (`vector_zeros`). An object with any other access (an element that is read or written, an address
  that escapes, an unsigned comparison's helper) stays in memory, and the instructions read and write it there.
- So a function that only passes a vector on, builds one, or takes one by value has it in a register as well:
  `simd_splat` is a multiplication, `movq` and `pshufd`, and a callee reads its parameter with one load. The caller
  stores the argument with one store of 16 bytes (`Opt::parts`, `pathb-cg.md`, "Memory"): two stores of 8 that a load of
  16 reads make the processor wait for both, which was a fifth of the scanners' time.
- `vector_tests` (after the first value numbering): "is any byte set", written as the halves' `or` against 0, is
  `pmovmskb` and a test when each byte of the vector is 0 or 0xff (the result of comparisons, and of `& | ^` of such),
  and every use of the `or` is such a comparison. A vector that is no mask keeps the halves: its top bits do not say
  whether a byte is set.
- A helper of this kind throws nothing, so a call of one in a `try` block does not end its block (`parse.cpp`).

`tests/cases/vector_values.cpp` compares every operation and lane size with the same operation on the elements, and
has a vector that lives across a call, one that a loop carries, one that only some paths store to, a destination
that is an operand, a scanner, functions that are not inlined and take a vector by value or build one, the test for
any byte of a mask and of a vector that is none, and a structure of 16 bytes that is no vector. Not done: unsigned
comparisons (a bias and `pcmpgt`), lanes of 8 bytes in comparisons (SSE4.1), products, shifts, floats, 32-byte
vectors, and the other targets.

## Front-end fix

EDG's constexpr interpreter holds a vector as one value per element, so it folded a cast between element types,
`(v2di)(v16qu){10, 1}`, element by element in a declaration's initializer. The cast now goes through the target bytes,
as `__builtin_bit_cast` does, and `__builtin_bit_cast` accepts vectors (`3rd/edg`, interpret.c, GH #10).

## Tests

- `tests/cases/vector_ops.cpp`: generic vectors, portable, with an IR golden.
- `tests/cases/qbe_vector_intrinsics.cpp`: SSE2 and AVX2 intrinsics, x86 only. It has no IR golden, because the
  helpers' bodies come from the host's `<immintrin.h>`.
