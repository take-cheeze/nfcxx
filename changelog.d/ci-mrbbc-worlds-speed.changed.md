- CI: the `mrbbc-worlds` job runs its 42 worlds from one queue, 4 at a time and the heaviest first
  (`tests/bc2cpp/run_worlds.rb --jobs 4`), instead of four fixed shards of which the slowest ran ~4 min past the others, and
  its log now ends with each world's time (`== world timings`; `run_parallel.sh` also prints each command's time and a
  command's summary file). The weights of `worlds-mrbbc.list` are measured seconds, set by the new
  `scripts/ci/rebalance_worlds.rb` from such logs. The job restores `mrbbc_lower` and Onigmo from the test job's cache (the
  lowerer's stamp decides whether it is current; ~1 min of one compiler otherwise).
- The worlds do the same checks with less waiting: the Path B script worlds run their cases on every core
  (`compiled_run.rb --jobs`, the CRuby side while the native build is made; the cases, their comparison and the report are
  unchanged), and the per-case CRuby reference runs without YJIT (`ScriptWorldReferenceRuby.command(yjit: false)`: a case is
  tens of milliseconds, ~21 ms a start against ~38 ms with YJIT). The SSA inputs of `pathb_ssa_qbe`, `pathb_egraph`,
  `pathb_ssa_structurize` and `pathb_structure` are made on every core without a Bundler start per tool run
  (`tests/bc2cpp/pathb_ssa_inputs.rb`; the same files byte for byte); the small differential harnesses
  (`mrbbc_ssa_*.rb`, `mrbbc_quote_scan.rb`, `mrbbc_driver_tokens.rb`) start their reference without Bundler (each start was
  ~130 ms under `bundle exec`) and build and run the three value layouts at once (`tests/bc2cpp/mrbbc_harness.rb`);
  `pathb_c_emit_irs.rb` lowers its inputs at once; the optcarrot world takes and builds its world image while the booted
  program is built and CRuby runs.
  Locally (4 cores, same machine): all worlds 633 s -> 291 s wall (work 1864 s -> 1146 s); e.g. pathb_borrowck 222 s ->
  49 s alone, pathb_ssa_qbe's inputs 151 s -> ~15 s, pathb_ssa_tokenizer 14.6 s -> 2.8 s alone.
