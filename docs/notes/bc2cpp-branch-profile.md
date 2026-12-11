# bc2cpp: profile-guided hints on the program's own branches (BRANCH_PROFILE)

BRANCH_HINTS (`bc2cpp/tools/bc2cpp/branch_hints.rb`) predicts the compiler's own guards: tag tests, class guards,
bounds tests. It leaves the program's own conditional branches bare (JMPIF / JMPNOT / JMPNIL: `if`, `unless`, `while`,
`&&`, `||`, `&.`, case arms), because no static rule knows which way they go. BRANCH_PROFILE
(`bc2cpp/tools/bc2cpp/branch_profile.rb`) predicts them from a counted run.

## Naming a branch

A branch is `DIGEST:ADDR`: its irep's `content_digest` (a hash of the irep's own code) and the JMP's bytecode address.
Both are the same in every bc2cpp run over the same sources, whatever the environment, so the build that counts and
the build that is hinted agree without line numbers. A branch compiled into several copies (CALL_INLINE into several
callers, a block body inlined into a loop) is one key and gets the sum of the copies' counts. Methods with identical
bytecode share a digest and so share their counts.

## Counting

`--profile-ir` writes instructions per line (Ir), not executions, and an inlined `mrb_test` is counted on its header's
lines, so the Ir of a generated `if (!mrb_test(r5)) goto L12;` line cannot give the branch's taken ratio. Its call
records can: each is an exact count of one call site. So the counting build is generated with
`BC2CPP_BRANCH_MARKS=1`, where every program branch is, on its one line,

```c++
{ if (!mrb_test(r5)) { bc2cpp_br_t(); goto L12; } bc2cpp_br_n(); } /* bc2cpp-br 23b1f0d7efb01cc7:16 */
```

`bc2cpp_br_t` / `bc2cpp_br_n` are empty weak noinline functions defined in each translation unit (BranchProfile::PROBES).
Compiled by `nfcxx --profile-ir` and run with `NFCXX_PROFILE_IR=file.cg`, the .cg's `calls=` records of the two probes on
that line are the taken and fall-through counts. `bc2cpp/scripts/bc2cpp/branch_profile_from_cg.rb --sources KEEPDIR
file.cg` reads them (name compression and `fi=` file switches included), maps each record's line to the marker on it in
the kept sources, and writes the profile: `KEY TAKEN NOT_TAKEN` per line, sorted.

The marks change nothing else in the generated code: element_read_roots.rb and keep_summary.rb list the probes as calls
that run no Ruby code (without that, a probe call between an element read and its use turned `bc2cpp_getidx` into
`bc2cpp_getidx_kept`). The check verifies that the marked output minus the marks is the plain output.

For optcarrot, `OPTCARROT_PROFILE_IR` (bc2cpp/tools/optcarrot_probe/profile_ir_build.rb) builds the gem's translation
units with `nfcxx --profile-ir` and runs them counting:

```
cd rpg-maker-clone
flock .../optcarrot.lock env NFCXX=/path/to/nfcxx BC2CPP_BRANCH_MARKS=1 OPTCARROT_PROFILE_IR=$OUT/optcarrot.cg \
  OPTCARROT_KEEP_DIR=$OUT/keep BUNDLE_GEMFILE=.../Gemfile BC2CPP_WORLD_ROOT=$PWD \
  bundle exec ruby .../bc2cpp/tools/optcarrot_probe/compiled_run.rb 180
ruby .../bc2cpp/scripts/bc2cpp/branch_profile_from_cg.rb --sources $OUT/keep -o $OUT/branches $OUT/optcarrot.cg
```

## Hinting

`BC2CPP_BRANCH_PROFILE=FILE` reads the profile. A branch that ran at least `BC2CPP_BRANCH_PROFILE_MIN` times (1000)
and whose minority side ran at most `BC2CPP_BRANCH_PROFILE_BIAS` of the time (0.1) gets `mrb_likely` / `mrb_unlikely`
on its jump condition. If the minority side never ran and the branch ran at least `BC2CPP_BRANCH_PROFILE_COLD_MIN`
times (10000; 0 turns it off), that arm is also a cold arm (`BC2CPP_COLD_ARM`, a GCC cold label): `if
(mrb_likely(C)) goto L; else { BC2CPP_COLD_ARM }` for a fall-through that never ran, `if (mrb_unlikely(C)) {
BC2CPP_COLD_ARM goto L; }` for a jump never taken. Each hinted line ends with `/* BRANCH_PROFILE KEY */`.
`BC2CPP_BRANCH_HINTS=0` drops these hints with all the others. Without the two variables the output is byte-identical
to the output before BRANCH_PROFILE.

`bc2cpp/scripts/bc2cpp/branch_profile_check.rb` checks it on a fixture: plain output unchanged (and unchanged under a
profile of other branches or one under the thresholds), marks on every program branch and nothing else, exact counts
from a real `nfcxx --profile-ir` build of the marked fixture (when an nfcxx with Path B is found: `NFCXX=`), hints at
exactly the biased branches, hinted minus hints equals plain, and interpreted and compiled runs agree.

## optcarrot

Shard balancing (shard_output.rb, shard_colocate.rb) measures the code without marks and hints
(`BranchProfile.plain_bytesize`), so the hinted build places every method in the same translation unit as the plain
one: each hinted shard minus its hints is byte-identical to the plain shard (temp-dir paths aside). The counting build
above was made before that change and placed some owners in other shards; its counts are by key, so that does not
matter to them.

### Counting build (Lan_Master.nes, 180 frames)

- 1127 marked program-branch lines, 407 of which ran; every probe call record fell on a marked line. Checksum 59662, as
  every other runtime. Counting with probes: 40.3 G Ir (the unmarked profile build: 39.4 G).
- 204 branches ran at least 1000 times; 161 of them have a minority side of at most 10%; 32 of those never took their
  minority side in at least 10000 runs. The hottest are PPU's: `wait_one_clock` step (13.2 M, 99.96% taken, in 33
  copies), `render_pixel` (10.7 M each, four branches, three never go the other way), `update_address_line`,
  `evaluate_sprites_odd`.
- The hinted build: 161 keys hinted on 260 lines (copies): 188 `mrb_likely`, 72 `mrb_unlikely`, 46 with a cold arm.

### Speed (gcc -O3 build, `compiled_run.rb 180`, each run a fresh build)

Interleaved, rounds 1-3 baseline first, rounds 4-5 hinted first; frames/s of the 180-frame run / hot-path:

| round | baseline | hinted |
| --- | ---: | ---: |
| 1 | 162.84 / 198.93 | 159.40 / 177.01 |
| 2 | 192.43 / 221.41 | 213.60 / 244.68 |
| 3 | 196.67 / 223.09 | 211.93 / 239.74 |
| 4 | 213.31 / 244.95 | 216.33 / 257.86 |
| 5 | 201.94 / 236.49 | 201.98 / 229.37 |
| best | 213.31 / 244.95 | 216.33 / 257.86 |

Checksums 59662 (180 frames) and 38895 (18) in every run. Best of five: +1.4% on the 180-frame run, +5.3% hot-path;
round by round the hinted build was ahead in three rounds, even in one and behind in one. The machine's load changed a
lot between rounds (round 1 ran under other builds; a container restart came between rounds 3 and 4), so the gain is
at most a few percent and not clearly above the noise. GCC's own static heuristics already guess most of these
branches (loop tests, `nil` checks); the hints mostly move code layout in PPU's hot methods. Not made the default: a
profile is a build input, and one ROM's profile is not every program's.
