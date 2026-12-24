# Path B: GCC's nested functions in C

GCC's C takes a function definition in a block. EDG has no such thing: it refuses the body. On Path B, in the GNU dialects of C
(`-std=gnu17`, the default), they work on x86-64 and arm64 Linux. The gcc backend, which uses EDG's own C generator, still refuses them.

## Front end (`be/nfcxx_nested.h`, hooks from `scripts/setup-pathb.sh`)

- `decls.c`: a function body in a block is scanned where it stands, as a lambda's is. The function is `static` and has no linkage: it hides
  a function of the same name outside and is never merged with it. `auto int f(int);` declares one that is defined later in the block.
- `func_def.c`: a stack of statements of its own for the body; the function is noted with the one around it.
- `symbol_ref.c`: "used before it is set" does not look past the nested function.
- `scope_stk.c`: `__label__ x;` without a use of `x` is no error; an `auto` declaration without its definition is one.
- `il.c`: the size of a variable-length array of the function around it is an error (see below), not a crash.

## Back end (`be/nfcxx_nested_ir.h`)

- Names: `NAME.N`.
- A nested function that uses variables of the functions around it takes one more parameter, before its own: the address of its environment, an
  array of pointers in the frame of the function around it (`$"NAME.N.env"`). An element is the address of a variable, or the environment of
  another nested function that it calls. Which ones need an environment is found before anything is lowered (`ir_nest_module`).
- A nested function is lowered before the one around it, which then knows what to put in the array. The array is filled where the function around
  it is entered; with OpenMP, where the block the function stands in is entered, as its variables may be each thread's own.
- A direct call passes the environment as any argument: the IR's passes need to know nothing about it.
- The address of a nested function without an environment is a plain function address. It stays good after the function around it returns.
- The address of one with an environment is a trampoline's: code in front of the array (48 bytes) that loads the environment into the static chain
  register (`rax` on x86-64, `x9` on arm64: QBE's `env` parameter) and jumps to `NAME.N.entry`, which passes it on. `__nfcxx_trampoline`
  (`be/nfcxx_ldrt.c`) writes the code and makes the page of the stack executable (`mprotect`); the program needs no executable-stack
  mark. As with GCC, the address is good until the function around it returns.
- `(param %e "env" (ptr void) (static-chain))` is that parameter in the IR; the wasm emitter refuses it.

## OpenMP

A nested function that stands in a construct sees the thread's copy of a variable that the construct's clauses privatize. One that stands
outside of it sees the variable there, also when it is called from the construct. GCC 13 has the second rule for both, and crashes on a nested function
in the body of an `omp for` loop.

## Refused

- `goto` out of a nested function (to a `__label__` of the function around it).
- The size of a variable-length array of the function around it, or a type that has one: `sizeof a`, `a[i][j]` with a variable inner size, a typedef. It is found
  when that function is lowered, which is after the nested one. Elements of `int a[n]` and `int a[n][3]` can be used.
- The address of a function with an environment on macOS and Windows, if it is variadic, if it returns `long double`, or on arm64
  if its type needs one of the call thunks (`scripts/pathb-a64-thunks.rb`).
- With OpenMP, a nested function with an environment in a block that has a `case` or a label of its own.

## Tests

`tests/pathb-nested/run.sh` (compared with gcc; the refusals of `refused.txt`), and `nested.c` in `tests/pathb-omp`.
