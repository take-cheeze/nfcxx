# Rust edit latency and runtime roadmap

The main goal is a shorter edit, build and run cycle for Rust programs that need
a standalone native executable. A second goal is faster generated code. Keep
correctness tests against rustc alongside both sets of measurements.

## What the comparison measures

The [shared benchmark](mrustc-speed.md) runs the same Rust source in three tools.
These medians are milliseconds on a shared Linux x86-64 host. Lower is better.
They record the initial five-trial comparison, before function caching and
persistent compiler sessions. Use a new paired run to evaluate current changes.

| Workload | nfcxx + LLD | Relax | rustc -O |
| --- | ---: | ---: | ---: |
| Cold start to first output | 2536 | 787 | 121 |
| Repeat to first output | 246 | 61 | 120 |
| Seed edit to first output | 3134 | 165 | 128 |
| Integer mixing | 9.35 | 9.63 | 8.72 |
| Slice reduction | 3.37 | 1.98 | 0.65 |
| Floating-point recurrence | 7.41 | 5.56 | 5.22 |

Each invocation started a fresh process. Relax can defer work until after first
output. The kernel measurements use warmed iterations. The Rust native driver
does not invoke the separate borrow checker. These numbers say little about
large Cargo workspaces, peak memory or patching a running process.

In separate paired experiments, the SSA cache reused 107 of 115 functions on
a seed edit, and keeping library metadata loaded reduced median edit time by
23%. The runs had different host loads. Do not add the percentages or divide
times from different runs. See [methods and results](mrustc-speed.md) and
[how to run a session](mrustc-monomir.md#persistent-compiler-session-on-linux).

On Linux x86-64 a fresh build now starts mrustc from a saved image of the
bound standard library. In a later paired run the frontend for the benchmark
took 72 ms in a new process, down from 1177 ms, and a standalone edit build
took 723 ms, down from 1780 ms. A whole rustc build took about 180 ms and a
Relax edit 117 ms on that host. The remaining time is in the backend stages.

## Where the designs differ

[Relax at the tested revision](https://github.com/makepad/relax/tree/044548143c2c52f8a9b96765ab65a630052bb6fc)
runs Cargo packages under a JIT. It compiles functions on demand, optimizes hot
functions while running, and can replace function bodies in a live process.
Changes to layouts, imports and trait or impl headers can require a restart.
Its run mode can check borrows in the background. Relax also provides package
checks and tests, breakpoints, panic inspection, hang diagnosis, profiling and
heap snapshots. Its [known gaps](https://github.com/makepad/relax/blob/044548143c2c52f8a9b96765ab65a630052bb6fc/libs/relax/KNOWN_GAPS.md)
are one reason to keep rustc as the correctness reference.

Our Linux session forks before parsing, and a fresh process maps the same
state from a file. An edit still passes through mrustc,
including type checking and MIR generation. The native backend can reuse
optimized SSA for unchanged functions, then emits QBE input and assembles
and links the program. The resulting executable runs independently of the
compiler. The separate [borrow checker](mrustc-borrowck.md) works on
monomorphized MIR, which loses some source-level lifetime information.

## Implementation order

| Work | How to verify it |
| --- | --- |
| 1. Reuse machine code for unchanged functions | Check symbol bindings, relocations, shared constants, data edits and toolchain invalidation. Measure cold overhead and time saved on a one-function edit. |
| 2. Keep the Ruby translator and SSA backend warm | Isolate mutable per-build state. Compare a long sequence of unrelated programs, failures and retries with fresh processes. Track resident memory. |
| 3. Bind standard library metadata once where safe | Start with dependency-free core. Only extend to alloc and std when the complete dependency graph is available. Compare MIR byte for byte. Done for sessions and, through the saved image, for fresh processes. |
| 4. Improve numeric code and SIMD coverage | Test saturating float casts, constant 128-bit operations, memchr, slice tails and alignment. Compare exact results with rustc before timing vectorized loops. |
| 5. Inline small calls | Measure iterator adapters and generic wrappers. Track code growth, compile time and stack use. |
| 6. Reuse type checking and MIR | Track dependencies on traits, impls, macros and layouts. Edit each dependency and compare diagnostics and executable output with a clean build. |
| 7. Explore in-process linking | Start with replaceable function bodies. Require a restart when signatures, layouts or live state make replacement unsafe. |
| 8. Evaluate tiered compilation and live inspection | Measure startup, warm throughput, memory growth and debugging quality separately. Keep standalone native builds available. |

The first five items can benefit native builds without a JIT. Move a Rust
optimization into shared Path B only after testing other frontends and the
compiled mrbbc helpers. For backend caches, record both the hit count and the
wall time. A high hit rate can still lose time to process startup or linking.

## Parallel correctness and tooling work

- Expand [borrow-check coverage](mrustc-borrowck.md#next-steps) for child
  reborrows, partly moved enums, mutable iterators and containers of references.
- Track unsupported intrinsics and cast semantics in the
  [monomir translator](mrustc-monomir.md). Test both execution and diagnostics.
- Extend Cargo workspace tests to feature changes, build scripts, macros and
  dependency edits. Compare package-level check and test workflows.
- Add per-stage timing and cache diagnostics before investing in runtime
  inspection. Measure memory and stack usage on representative programs.

## Proposed targets

These are goals for the shared benchmark. Report native build completion and
time to first output separately. Keep cold and unchanged runs in each comparison.

| Metric | Near term | Longer term |
| --- | ---: | ---: |
| Cached rebuild | under 100 ms | under 30 ms |
| Function-body edit | under 500 ms | under 100 ms |
| Comment-only edit | under 200 ms | under 30 ms |
| Kernel time relative to rustc -O | at most 1.5× | at most 1.1× |

Report each kernel individually. Expand the workload set before drawing broader
conclusions about Rust performance.
