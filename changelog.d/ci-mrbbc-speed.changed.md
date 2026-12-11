The mrbbc CI suites spend their time on the programs under test instead of on rebuilds and process starts:
- `tests/mrbbc/lower/run.sh` and `tests/nfcast-rb/run.sh` compile their programs with the new
  `bc2cpp/tools/mrbc_rb/bin/mrbc_rb_batch` (mrbc_rb in-process, one Ruby per core; the same RITE bytes as one `mrbc_rb` per
  program, which still runs for any program the batch does not compile). The ~1200 Ruby starts of a lowering run were most of
  its CPU time.
- The lowerer the suites test is built by `tests/mrbbc/lower/build_lower.sh` (the same -O1, warnings as errors), kept in
  `build/mrbbc/lower-test` by a digest of the compiler, the flags and every file the sources read, and built in the
  background; the lowering, nfcast-rb, world-dump and world-image suites share it. `scripts/nfcast-rb-build.rb --cached OUTPUT`
  copies a host kept in `build/nfcast-rb` (rebuilt when its stamp is not up to date).
- `scripts/setup-mrbbc.sh` skips the build when `build/mrbbc/mrbbc_lower.stamp` holds the digest of the same build, and a
  rebuild of `mrbbc_lower` or of QBE (`scripts/setup-qbe.sh`) that gives the same bytes keeps the old file's time. Before, the
  rebuilds in `run_native_program.sh` (about a minute each) left the native `pathb-qbe-emit` stale, so the lowering run after
  it (value 16) ran the emitter under CRuby: about 3 minutes instead of 1.5.
- `tests/mrbbc/runtime/run.sh` builds its fiber, crmath, gc and native-gem tests at once; the nfcast-rb suite runs `multi.sh`
  alongside its programs and starts a program as soon as a slot frees (`wait -n`); the separate gem parts compile at once.
Outputs are unchanged. Locally (4 cores, lowerer and hosts already kept): the lowering suite 85 s -> 32 s (C backend
98 s -> 44 s, nfcast-rb backend 108 s -> 40 s), the runtime suite 66 s -> 17 s, nfcast-rb 175 s -> 36 s, world-dump
60 s -> 4 s, world-image 89 s -> 31 s, `run_native_program.sh` 71 s -> 3 s.
