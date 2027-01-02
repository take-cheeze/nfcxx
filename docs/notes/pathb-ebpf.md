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
is checked too: `tests/pathb-ebpf/rust_triangle.rs` is built with `mrustc --crate-type rlib -C codegen-type=monomir`, lowered with
`scripts/monomir-to-pathb.rb --lib`, and the golden `rust_triangle.ir` is kept. The monomir IR has three forms the emitter
accepts and ignores or maps: `abi-type` headers (ignored: no aggregates), `(weak)` linkage (ignored: a closed program), and
`(unreachable)` (`__builtin_unreachable()`). Labels no `goto` reaches are dropped.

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
- Packet pointers (tc, `BPF_PROG_TYPE_SCHED_CLS`): an integer read through a context pointer (`(load unsigned_int ...)`
  of `data` at offset 76 or `data_end` at 80) converted with `i2p` becomes a `void *` local. Pointer `offset` (constant) and
  `index` (constant index, element size 1 to 8) give the packet pointer plus a constant. Pointers compare with `eq ne lt.u
  le.u`. A byte load through a packet pointer is a typed load (`*(const T *)p`), one `ldx`: `__builtin_memcpy` from an
  address of unknown alignment becomes byte loads at offsets that are not fields, which the verifier rejects. `i2p` is
  accepted only of an integer whose single definition is a load through a pointer (a context field); any other integer is
  refused. A variable packet index is emitted as base + index * size with no check of its own: the program must make the
  check (e.g. `d + i + 1 > e` before `d[i]`), and the verifier proves the access or rejects it (`cpp_pkt_sum`, `cpp_pkt_sum_unchecked`).
- Helpers: a call to a name in `Emitter::HELPERS` becomes a call to the kernel helper by id. Any other undefined callee is refused.
- Maps: a global that is an array of N scalars, in section `maps` (`(section "maps")`: a BPF array map) or `maps.hash`
  (a BPF hash map): u32 keys, values of T, N entries. The emitter writes its definition (`struct nfcx_map_def`) into the
  `maps` section; the program refers to it by a relocation. The runner creates the map with `BPF_MAP_CREATE` and patches
  the `ld_imm64` relocations with the map's fd (`BPF_PSEUDO_MAP_FD`). Other globals are refused.
  `bpf_map_lookup_elem` (id 1), `bpf_map_update_elem` (id 2) and `bpf_map_delete_elem` (id 3) take a map, a pointer (a
  stack slot or a pointer register) and, for update, an integer flags value.
- kprobe: `; PROG-TYPE: kprobe` with `; LOAD-ONLY`. The context is `struct pt_regs` (x86-64 layout in the C++ struct). The
  kernel's test run does not take kprobe programs, so the suite checks only that the verifier accepts the program.
- Refused with a reason: checked arithmetic (`cadd` ...), division and shifts, `trap` and `unreachable` (eBPF has
  no trap instruction), indirect or variadic calls, globals, and any other form. A refusal exits 3, and nothing is
  written.

The entry function takes no parameters, or one pointer (the context), and returns an integer. It becomes `int nfcx_prog(void *ctx)` in section
`prog`. The function name is not `prog`: the BPF backend reports "symbol 'prog' is already defined" when they match.

## What is checked

`tests/pathb-ebpf/run.py` runs 16 cases. Hand-written IR covers integer arithmetic through a call, 8-bit wraparound,
truncation of a 64-bit constant, unsigned comparison of `0xFFFFFFFF`, a loop with a label and a backward `goto`, and three
refusals (a checked add, a recursive call, a store through the context pointer). Three C++ cases come through `cpfe`:

- `cpp_triangle`: a `for` loop summing 1..10, returns 55 (the front end folds it to a constant, so it is 2 instructions).
- `cpp_lcg_loop`: a 200-step LCG with a data-dependent branch, returns 73 (`g++ -O0` agrees). clang keeps the loop, so the
  program is 17 instructions with a backward jump, and the verifier walks it to `exit`.

- `cpp_ctx_len`: an entry that takes a `struct __sk_buff`-shaped context and returns `len * 2 + 1`. The kernel's test
  run gives len 50, so it returns 101. The verifier accepts the load from the context.

Packet access (tc, `PROG-TYPE: sched_cls`), the forms above:

- `cpp_pkt_bytes`: the bounds check `d + 4 > e`, then `d[0]*1000 + d[1]*100 + d[2]*10 + d[3]`. `; DATA:` puts 1 2 3 4 at the
  start of the test packet, so it returns 1234.
- `cpp_pkt_short`: the check `d + 65 > e` fails for the 64-byte packet, so it returns -1.
- `cpp_pkt_unchecked`: the same read without the check. The emitter accepts it and the kernel verifier rejects it
  (`VERIFIER-REJECT: invalid access to packet`).
- `refuse_i2p_integer` (a constant converted to a pointer) is refused.

All 16 pass on this container's kernel (6.18).

The verifier's log is large for a loop, and the kernel returns ENOSPC when the log overflows, even for an accepted
program. The runner therefore uses a 16 MB log buffer. A load that fails with ENOSPC and a 64 KB buffer does not mean the
program was rejected.

## Limits and open points

- The verifier has now accepted a real loop (`cpp_lcg_loop`), with a constant trip count. A runtime-bounded loop is not
  tested: the entry takes no parameters and the context is not in the IR, so no runtime value reaches the loop.
- `%` (`crem`) and shifts are refused, so the C++ cases avoid them.
- The context is read-only and only loaded. Packet reads are the forms above, and only on tc. Helper calls are limited to
  the zero-argument helpers in `Emitter::HELPERS` (`bpf_ktime_get_ns` id 5, `bpf_get_smp_processor_id` id 8): each is
  called through its id, as libbpf does. Helpers with arguments are limited to the table above. A variable index into a packet is emitted without a check of its own; the
  program's check must precede the access, and the verifier enforces it.
- Socket filters do not allow `data` and `data_end` on this kernel (both 4- and 8-byte reads are `invalid bpf_context
  access`), so packet reads need `sched_cls`. The kernel's test run of a tc program passes all 64 bytes (no header is
  stripped): `data_end - data` is 64.
- The program type is `BPF_PROG_TYPE_SOCKET_FILTER` by default, `sched_cls` with `; PROG-TYPE: sched_cls`, or `xdp`
  with `; PROG-TYPE: xdp`. The socket filter and tc contexts are `struct __sk_buff`; an XDP context is `struct xdp_md`
  (data at 0, data_end at 4). The C++ tests declare the fields they use, and the verifier checks the offsets. An XDP
  verdict test (`cpp_xdp_verdict`, `cpp_xdp_drop`) returns XDP_PASS (2) or XDP_DROP (1) from a packet byte. A kprobe
  program has a different context again (`pt_regs`), and the kernel's test run does not take it. On a socket filter the kernel's test run
  strips a 14-byte Ethernet header (len = data size - 14), which `cpp_ctx_len` depends on.
- mrbbc: `mrbbc_lower` output calls the runtime (`tests/mrbbc/runtime/mrbrt.c`: heap, strings, symbols, printing),
  which is refused. A Ruby program reaches this emitter only where it is integer-only, e.g. a fixed-state integer
  kernel that the lowering already compiles to plain IR.

