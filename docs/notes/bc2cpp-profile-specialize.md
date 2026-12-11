# bc2cpp: specialization plans from exact instruction counts

`BC2CPP_SPECIALIZE` (`bc2cpp/tools/bc2cpp/codegen_entry_specialize.rb`) compiles a second, guarded body of a method under
the assumption that some parameters are exactly one class. Its plan was written by hand. This note is about generating
it from two measurements of optcarrot: where the generated code's instructions go (`nfcxx --profile-ir`,
`docs/notes/profile-ir.md`) and which parameter classes the run saw (`BC2CPP_TRACE_TYPES`).

## Tools

- `OPTCARROT_PROFILE_IR=FILE` (`bc2cpp/tools/optcarrot_probe/compiled_run.rb`, `profile_ir_build.rb`): after the
  normal gcc build, the compiled gem's translation units (register.cxx with shard 0, and shards 1 to 3) are compiled
  again by `nfcxx --profile-ir -O2` in parallel, with the gem's own `-D`/`-I`/`-std` flags as mruby gives them. They
  are linked in front of the gcc-built `libmruby.a` (`-no-pie`: Path B's objects have absolute relocations), so the
  gem's gcc members are never pulled. The 180-frame run is repeated with counting on, and FILE is written in
  callgrind's format. Only the generated code counts: mruby's VM and C functions, libstdc++ and libc are gcc's. `NFCXX`
  names the driver (default: the `nfcxx` next to the bc2cpp tree; it needs a built Path B). The 4 units take about
  12 to 16 minutes in parallel on 4 cores; the counted run takes 7.4 s, against 1.1 s for the gcc build.
- `bc2cpp/scripts/bc2cpp/specialize_plan.rb --cg FILE --sources KEEP_DIR TRACE...` writes the plan. It takes the
  self Ir of each generated `_impl` (`_spec_impl` included). With `--sources` (the run's `OPTCARROT_KEEP_DIR`), a
  cost line inside an `_impl` body counts for that method wherever Path B inlined it. Without it, `PPU#open_pattern`,
  inlined into all its callers, has no Ir at all; with it, it has 0.61%. Each method with traced required positional
  parameters gets the parameters that one class reached on every call, where that class has an exact entry test and no
  static fact proves it already. `--refused LOG` drops the methods bc2cpp kept generic in an earlier run (compiled_run.rb
  now prints bc2cpp's `specialize:` lines). `specialize_plan_check.rb` covers it on a fixture.

`BC2CPP_SPECIALIZE` already reached bc2cpp through compiled_run.rb's environment; nothing else was needed.

## optcarrot, 180 frames

Profile (shared at `build/bc2cpp/profile/`): 39,384,668,343 Ir in the generated code, checksum 59662. Top self Ir:
`PPU#render_pixel` 14.3%, `PPU#main_loop` block step 11.0%, `bc2cpp_embed_store_unfrozen` 10.4%,
`bc2cpp_ary_entry` 5.0%, `bc2cpp_embed_store_at_unfrozen` 4.0%, `CPU#run` 3.7%.

The hot methods mostly take no parameters, or take Symbols and booleans, which have no exact test (`CPU#branch` 1.41%,
`CPU#zpg` 0.96%, `CPU#r_op` 0.47%). Every candidate the trace allows together has under 0.9% of the Ir.

| plan | rows | specialized by bc2cpp | own Ir of the specialized methods | total Ir |
| --- | ---: | ---: | --- | --- |
| none | | | | 39,384,668,343 |
| plan1 (default `--min-share 0.0005`) | 4 | 1 (`APU#proceed`) | 62.6 M to 51.7 M (-17.5%) | 39,486,271,178 (+0.26%) |
| plan2 (`--min-share 0 --refused` plan1's log, top 40) | 40 | 23 | 88.1 M to 72.7 M (-17.5%, -15.4 M Ir) | 39,553,956,955 (+0.43%) |

Of plan1's other rows, `PPU#open_pattern` and `APU#clock_dmc` stayed generic because the assumption changed nothing,
and `PPU#poke_2007` because it has block fallback regions. In plan2, 17 rows stayed generic: no change, or block
fallback regions.

The specialized bodies do what they should: per method, -5% to -35% Ir, with a few small ones up (`PPU#sync` +34%,
`Triangle#poke_3` +56%, at under 2.4 M Ir each). But the whole saving is 15.4 M Ir, 0.04% of the total. The totals
move more than that, and in the other direction, for an unrelated reason. The plan changes the code's size, so
methods move between shards, and Path B inlines differently in each unit. `CPU#branch` is byte-identical C++ in the
same shard in both builds, yet it went from 555 M to 727 M Ir, and `bc2cpp_fixnum_mul` from 59 M to 178 M. Compare
totals across builds only with the shard layout fixed. The per-method figures above do not depend on it.

Hot-path fps (gcc build, `(180 - 18) / (t180 - t18)`), the three binaries interleaved, 5 rounds, under the probe lock;
checksums 59662 / 38895 for all 30 runs:

| binary | best | median | runs |
| --- | ---: | ---: | --- |
| baseline | 228.25 | 223.22 | 228.3 219.0 223.2 225.6 220.9 |
| plan1 | 218.52 | 213.45 | 208.6 213.4 218.5 196.8 213.7 |
| plan2 | 229.11 | 219.80 | 192.4 225.6 219.8 195.4 229.1 |

No speedup. plan2's best matches the baseline's, within this box's noise. plan1's lower median comes from one method
at 0.16% of the Ir; that is layout, not specialization.

## Conclusion

The pipeline works end to end: counts, trace, plan, refusals fed back, and a second profile to check each row. On
optcarrot it has nothing worth specializing. The cost is in parameterless PPU methods and in runtime helpers
(`bc2cpp_embed_store_*`, `bc2cpp_ary_entry`, `bc2cpp_getidx`), which entry specialization does not touch. The same
counts point at those helpers as the next target.

Reproduce (in the world, under `flock build/bc2cpp/optcarrot.lock`): `OPTCARROT_PROFILE_IR=p.cg OPTCARROT_KEEP_DIR=k`,
then `BC2CPP_TRACE_TYPES=1 BC2CPP_TRACE_TYPES_OUT=t.tsv` (a traced build is one translation unit), then
`specialize_plan.rb --cg p.cg --sources k --out plan t.tsv`, then `BC2CPP_SPECIALIZE=plan` (with `OPTCARROT_PROFILE_IR`
again for the per-method check).
