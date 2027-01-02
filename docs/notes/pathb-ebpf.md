# Path B: an eBPF emitter (prototype)

Status: prototype. `scripts/pathb-ebpf-emit.rb` lowers a function of the Path B IR (`docs/notes/pathb-stage2.md`) to C99
for `clang -target bpf`. `tests/pathb-ebpf/run.py` builds each case, loads it with `bpf(2)` (the kernel verifier
checks it), runs it with `BPF_PROG_TEST_RUN`, and compares the result with `; EXPECT:`.

```
ruby scripts/pathb-ebpf-emit.rb --entry=main prog.ir > prog.c
clang -O2 -target bpf -Wall -Werror -c prog.c -o prog.o
llvm-objcopy -O binary --only-section=prog prog.o prog.bin     # raw instructions of the program
python3 tests/pathb-ebpf/run.py                                  # the whole suite
```

## Where it sits

The IR is the contract, so the emitter does not depend on the producer. C and C++ come from EDG (`back_end()`,
`be/nfcxx_ir.c`). Rust comes from mrustc's monomorphized MIR through `scripts/monomir-to-pathb.rb` (`docs/notes/mrustc-monomir.md`). mrbbc's lowering
(`tools/mrbbc`, `mrbbc_lower`) writes the same form. Any of these can feed this emitter, for the forms it covers.
Producers that the prototype was checked against: the hand-written IR cases in `tests/pathb-ebpf/`. No EDG or mrustc
build was available in this container (`3rd/edg` is empty), so the C++ and Rust front ends were not run through it.

## Subset

- Types: integers of 1 to 8 bytes, `bool`. Other types are refused (pointers, floats, aggregates).
- Registers become C locals. Slots (`(slot ...)`) become stack arrays of at most 512 bytes in total (the eBPF stack
  limit), accessed with `__builtin_memcpy` of constant size, so no pointer arithmetic reaches the verifier.
- Operations: `const`, `wadd wsub wmul wneg and or xor not`, `eq ne lt.s lt.u le.s le.u`, `iconv`, `load`, `store`,
  `set`, `let`, `if`, `block`, `goto`, `label`, `return`, `eval`, direct `call`.
- Calls: every function the entry reaches is emitted `static __attribute__((always_inline))`. The object has no calls and
  no relocations, so it is one program. Recursion is refused.
- Refused with a reason: checked arithmetic (`cadd` ...), division and shifts, `trap` and `unreachable` (eBPF has
  no trap instruction), indirect or variadic calls, globals, and any other form. A refusal exits 3, and nothing is
  written.

The entry function takes no parameters and returns an integer. It becomes `int nfcx_prog(void *ctx)` in section
`prog`. The function name is not `prog`: the BPF backend reports "symbol 'prog' is already defined" when they match.

## What is checked

`tests/pathb-ebpf/` holds 8 cases: integer arithmetic through a call, 8-bit wraparound, truncation of a 64-bit
constant, unsigned comparison of `0xFFFFFFFF`, a loop with a label and a backward `goto`, and three refusals (a
checked add, a recursive call, a pointer parameter). All 8 pass on this container's kernel (6.18): the five
programs are accepted by the verifier and return the expected values.

## Limits and open points

- The loop case passes, but clang constant-folds it to `return 55`, so the verifier does not see a real loop. Whether
  a loop with a runtime bound passes the verifier (bounded loops, kernel 5.3 and later) is not tested yet. The subset
  has no way to give the entry a runtime value: it takes no parameters, and the context is not in the IR.
- The context argument is ignored. A program that reads packets or tracing arguments needs the context and its
  helpers, which are not in the IR.
- Only `BPF_PROG_TYPE_SOCKET_FILTER` was tried (the test driver loads it). A real XDP or kprobe program needs its
  own context layout.
- mrbbc: `mrbbc_lower` output calls the runtime (`tests/mrbbc/runtime/mrbrt.c`: heap, strings, symbols, printing),
  which is refused. A Ruby program reaches this emitter only where it is integer-only, e.g. a fixed-state integer
  kernel that the lowering already compiles to plain IR.
- Nothing is committed yet.
