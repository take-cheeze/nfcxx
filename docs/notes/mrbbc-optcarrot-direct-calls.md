# Onigmo 6.2.0 on GCC 14+ and the mrbbc direct-call binding for optcarrot

Measured against the merged tree on Linux, Ryzen AI MAX+ 395, GCC 15.2, downloads of Ruby 4.0.7.

## The build breaker: Onigmo's `st.c` and `regparse.c`

Onigmo 6.2.0 calls `st_foreach(st_table *, int (*)(ANYARGS), st_data_t)` with arguments of the concrete
`int (*)(OnigUChar *, NameEntry *, void *)` signature. GCC 14 made `-Wincompatible-pointer-types` an error by
default, and Onigmo 6.2.0 does not build on this host's GCC 15.2. The failure blocked every mrbbc native build
that links the vendored onigmo, including the optcarrot benchmark and the lowerer suite. `tests/mrbbc/runtime/onigmo.sh`
now appends `-Wno-error=incompatible-pointer-types` to the caller's or configure's `-g -O2` defaults. The three
failing lowerer-suite tests (`regexp_last_match`, `regexp_union_escape`, `string_scan`) are unchanged by this: they
also fail on a vanilla tree on this host, because the pinned mruby's onigmo differs from this tarball.

## The binding gap: one computed `attr_reader id` in `Optcarrot::Config`

`Optcarrot::Config` calls `attr_reader id` in a `names.each { |n| attr_reader id }` loop. `attr_names` cannot
expand a variable, so `dyn_attr_site` sets `dyn_reader`, one shared method number that every identifier that the
program does not define elsewhere could be (mruby's run-time attribute). `direct_target_under` then inserted
`dyn_reader` into the candidate set of every identifier and refused binding everywhere (`defs=1 unique=2`).

`sh.dyn_scopes` now records the lexical scopes of bodies that have a run-time accessor site, and
`direct_target_under` skips the `dyn_reader`/`dyn_writer` candidate when the caller's class chain carries none of
those scopes (refusing instead where a mixin is in the chain, since a module's accessor could be defined on any
class that includes it). `Optcarrot::PPU`'s chain (`PPU`, `Object`) intersects no dyn scope, so its methods bind.
The same pass makes `block_self_prepare` and the `Kind::Block` caller case in `direct_target_under`: a self call in a
block that cannot be rebound (a literal block of a non-rebinding send, one whose home is an instance method) now
binds too.

## A raising `eval` no longer blocks the proof

Onigmo is not the only closed-world false positive: `eval` of a String lowers to `mrbbc_eval_string`, which raises
NotImplementedError, and cannot redefine a method. `direct_static_prepare`'s disabling `eval` now exempts a send
with no block and no literal name `"eval"`/`"instance_eval"`/`"class_eval"`/`"module_eval"` that the program does
not itself define — the branch that would raise before any redefinition, so the proof can proceed.

## Result

| Measurement | Before | After |
| --- | ---: | ---: |
| Direct self sends bound on optcarrot | 2 | 253 |
| Optcarrot 180 frames, checksum | 59662 | 59662 |
| Native hot-path fps (CRuby + interpreter) on this host | noisy (61-137 across 5 alternating runs) | noisy (108-137) |

The host is shared, so the alternating runs swing widely; checksum parity held in every run. The binding was
shown before the 253-site measurement by the lowerer's own `direct_static_sends:` count, and the direct calls
were verified end to end by the run's checksum and by the GC-stress lowerer suite (`MRBBC_GC_THRESHOLD=1`: the
same three onigmo-related regexp failures as the vanilla tree, nothing else).

The binding was the gating measurement for the hot path: optcarrot's CPU opcode loop is not dominated by dynamic
dispatch (the profile is ~75% device emulation work in `mrb_m367`, `mrb_m380`, `mrb_b64`, `mrb_m340` and friends)
but by the arithmetic and table accesses of the CPU and PPU.

## The AOT eval core does not fit the jump format

Building the `--opt` core at bundle-build time (the "build-time AOT core" option) was tried directly: the
`--opt-cpu=all` CPU core is one giant `run` method (93 KB of source, one 2,633-line case statement). Neither
`mrbc_rb` nor the fork's `mrbc` can encode its jumps: `OP_JMP` carries a signed 16-bit offset (`ops.h` `JMP,S`),
an `OP_EXT` prefix does not widen it in either the emitter (`mrbc_rb.rb` raises `Unsupported, 'jump beyond 16 bits'`)
or the VM (`opcode.h` `FETCH_S_1/2/3() = FETCH_S()`), and upstream mruby refuses the same method with `"too big jump
offset"` (`codegen.c`). The upstream hand-written `run` just fits (~1,100 lines); the optimized core is ~2.5x that.
That is why the `--opt` mode is documented for MRI's jump-table `case` construct and not for mruby
(`doc/benchmark.md`, `doc/internal.md`) — the generated core cannot be compiled by any S-format-jump compiler.

Consequence: no AOT wrapper around `--opt-cpu`/`--opt-ppu` can run in the closed world as the upstream generator
produces it. The only variant that lowers and runs, `--opt-cpu=trivial_branches,constant_inlining`, is a ~17 KB
method that specializes nothing on the hot path; it passed the checksum and gives no speedup. Sizing it out was
confirmed on CRuby (default 61.8 fps checksum 59662; `--opt` 157.3 fps checksum 59662 — the semantics are right,
the format is not).

Making the AOT route viable requires the generator to emit one-small-method-per-handler (or otherwise split
`CPU#run`), a substantial redesign of `CPU::OptimizedCodeBuilder`/`PPU::OptimizedCodeBuilder` in upstream optcarrot,
or a non-S jump opcode with a different operand format end to end. None of those is a mrbbc-side change.

## Reproducing

```sh
cd "$ROOT"
export BC2CPP_TREE_ROOT="$ROOT/bc2cpp"
export BC2CPP_WORLD_ROOT="$ROOT/build/bc2cpp/rpg-maker-clone"
export MRBC="$BC2CPP_WORLD_ROOT/3rd/mruby/bin/mrbc"
OPTCARROT_MRBBC_IMAGE=0 MRBBC_HOST_BACKEND=posix \
  PATH="$HOME/.local/share/optcarrot-runtimes/ruby-4.0.7/bin:$PATH" \
  ruby bc2cpp/tools/optcarrot_probe/mrbbc_run.rb \
    "$ROOT/build/bc2cpp/optcarrot.native.rb" \
    "$ROOT/build/bc2cpp/rpg-maker-clone/3rd/optcarrot/examples/Lan_Master.nes" 180 59662
build/mrbbc/mrbbc_lower --value=8 "$ROOT/build/mrbbc-name-facts.rite"   # prints "direct_static_sends: 253 sends bound direct"
```
