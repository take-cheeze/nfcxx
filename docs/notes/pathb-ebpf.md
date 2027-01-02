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
Checked producers: the C++ front end (`cpfe` from `scripts/setup-pathb.sh`, IR from `scripts/pathb-dump.rb --ir`) and
hand-written IR. The C++ cases are `tests/pathb-ebpf/cpp_*.cpp` with their IR goldens `cpp_*.ir`. The Rust route (mrustc)
has not been run through the emitter.

## Subset

- Types: integers of 1 to 8 bytes, `bool`. Other types are refused (pointers, floats, aggregates).
- Registers become C locals. Slots (`(slot ...)`) become stack arrays of at most 512 bytes in total (the eBPF stack
  limit), accessed with `__builtin_memcpy` of constant size, so no pointer arithmetic reaches the verifier.
- Operations: `const` (decimal or hex), `wadd wsub wmul wneg and or xor not`, `eq ne lt.s lt.u le.s le.u`, `iconv`, `load`,
  `store`, `set`, `let`, `if`, `block`, `loop` (with `break` and `continue`), `goto`, `label`, `return`, `eval`, direct `call`.
  A `continue` label is emitted only when a `continue` targets it.
- Calls: every function the entry reaches is emitted `static __attribute__((always_inline))`. The object has no calls and
  no relocations, so it is one program. Recursion is refused.
- Context: the entry may take one pointer parameter, the context. Loads through it at constant offsets
  (`(load T (offset ctx K))`, or `(load T ctx)`) become `__builtin_memcpy` from the context, which the verifier checks
  against the program type's context layout. A pointer may be spilled into a pointer-typed slot (C local), reloaded,
  passed to an inlined function, and tested with `nonnull` (always true for the context). Stores through a pointer are
  refused.
- Refused with a reason: checked arithmetic (`cadd` ...), division and shifts, `trap` and `unreachable` (eBPF has
  no trap instruction), indirect or variadic calls, globals, and any other form. A refusal exits 3, and nothing is
  written.

The entry function takes no parameters, or one pointer (the context), and returns an integer. It becomes `int nfcx_prog(void *ctx)` in section
`prog`. The function name is not `prog`: the BPF backend reports "symbol 'prog' is already defined" when they match.

## What is checked

`tests/pathb-ebpf/run.py` runs 11 cases. Hand-written IR covers integer arithmetic through a call, 8-bit wraparound,
truncation of a 64-bit constant, unsigned comparison of `0xFFFFFFFF`, a loop with a label and a backward `goto`, and three
refusals (a checked add, a recursive call, a store through the context pointer). Three C++ cases come through `cpfe`:

- `cpp_triangle`: a `for` loop summing 1..10, returns 55 (the front end folds it to a constant, so it is 2 instructions).
- `cpp_lcg_loop`: a 200-step LCG with a data-dependent branch, returns 73 (`g++ -O0` agrees). clang keeps the loop, so the
  program is 17 instructions with a backward jump, and the verifier walks it to `exit`.

- `cpp_ctx_len`: an entry that takes a `struct __sk_buff`-shaped context and returns `len * 2 + 1`. The kernel's test
  run gives len 50, so it returns 101. The verifier accepts the load from the context.

All 11 pass on this container's kernel (6.18).

The verifier's log is large for a loop, and the kernel returns ENOSPC when the log overflows, even for an accepted
program. The runner therefore uses a 16 MB log buffer. A load that fails with ENOSPC and a 64 KB buffer does not mean the
program was rejected.

## Limits and open points

- The verifier has now accepted a real loop (`cpp_lcg_loop`), with a constant trip count. A runtime-bounded loop is not
  tested: the entry takes no parameters and the context is not in the IR, so no runtime value reaches the loop.
- `%` (`crem`) and shifts are refused, so the C++ cases avoid them.
- The context is read-only and only loaded. A program that reads packets through `data` and `data_end` (bounds-checked
  packet pointers) or calls helpers is not in the subset: the IR has no helper calls for them, and the packet-pointer
  checks are not emitted.
- Only `BPF_PROG_TYPE_SOCKET_FILTER` is tried (the test driver loads it). Its context is `struct __sk_buff`; the C++
  test declares the first three fields, and the verifier accepts `len` (offset 0). An XDP or kprobe program has a different
  context layout, and the C++ struct must match it. The kernel's test run strips a 14-byte Ethernet header from the data
  it passes (len = data size - 14), which the test's expected value depends on.
- mrbbc: `mrbbc_lower` output calls the runtime (`tests/mrbbc/runtime/mrbrt.c`: heap, strings, symbols, printing),
  which is refused. A Ruby program reaches this emitter only where it is integer-only, e.g. a fixed-state integer
  kernel that the lowering already compiles to plain IR.

