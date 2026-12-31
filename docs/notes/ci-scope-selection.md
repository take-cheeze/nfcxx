# CI selection for isolated changes

Recent successful runs showed a median elapsed time of 21m14s for bc2cpp
(five runs) and 24m08s for general CI (four runs). Queueing and test execution
both contribute: in the corrected [PR #888 bc2cpp run](https://github.com/take-cheeze/nfcxx/actions/runs/42964179000),
the last shard waited 11m01s and then ran for 15m42s. Fixture setup had a
50-second median across 15 shards; shared library caches were working.

General CI starts 33–38 jobs in those samples, in addition to the separate
bc2cpp workflow. This change reduces general CI's runner demand for changes
whose execution is covered by the bc2cpp workflow, and for Markdown notes.

`scripts/ci-scope.rb` extends the existing `pathb-changes` job with a `full_ci`
output. Its selection policy is deliberately narrow:

| Change/event | General compiler suites | Path B suites |
| --- | --- | --- |
| PR containing only `bc2cpp/**`, `tests/bc2cpp/**`, or `docs/**/*.md` | Skip | Skip |
| PR containing any other path, including mixed changes | Run | Existing Path B selection |
| Push to main | Run | Existing Path B selection |
| Manual run or missing/empty comparison | Run | Run when comparison is unavailable |

The macOS arm64 suites, which were among the general ones, have a rule of their own on pull requests: see "The macOS
suites on pull requests" below.

Non-Markdown code/patch files under `docs/` retain general coverage. Workflow
and routing-policy changes also retain it. Deleted paths count; renames report
both names, so moving compiler code into a documentation tree cannot hide it.
Paths are NUL-delimited, preserving spaces and newlines. A failed git comparison
fails the selector instead of authorizing reduced coverage.

A pull request is compared with `HEAD^1`, the main that its checkout was merged into. The event's `base.sha` can be older,
and a diff from there also holds what others merged in between: it selected the macOS suites for a pull request that had
nothing about macOS.

The general `test` and `arm-test` jobs and `macos-suites` now wait for this
selection. Their dependent matrices retain normal dependency behavior. On an
isolated PR, only the selector and the required aggregation job execute in the
general CI workflow; the dedicated bc2cpp workflow keeps its existing triggers
and checks. This does not change branch-protection settings.

The required `build-and-test` name remains present on every run. Its gate
requires successful selection with explicit boolean outputs, success from all
selected jobs, and `skipped` from every unselected job. Failures, cancellations,
missing outputs, inconsistent selection and unexpectedly skipped selected jobs
fail the gate.

The gate also checks the legs of the `test` job. Its matrix is generated:
`scripts/ci-scope.rb` writes the entries of `.github/ci-test-matrix.yml` that
apply to the ref as the `test_matrix` output (the entries marked `gcc_only`
only for main), and `test` runs one leg per entry, named after it. The result
of `test` alone would pass a matrix that had lost a leg, so the gate takes the
same output from `NEEDS_JSON`, lists the jobs of the run (`JOBS_FILE`, written by
the step before it with `gh api .../actions/runs/$GITHUB_RUN_ID/jobs?filter=latest`;
the job has `actions: read`) and requires every named leg to have run and
concluded `success`. A `test_matrix` that is missing, not JSON, empty or has
unnamed or repeated legs fails the gate, and so does a run without its job list:
the check fails closed. With general coverage left out (`full_ci=false`) no
legs are expected and the list is not needed. The Path B selection agrees with the original regex on all
5,011 paths tracked at the change's base revision.

Validation: `ruby tests/ci/scope_check.rb` covers isolated and mixed changes,
ordinary and manual events, unknown paths, real git renames with unusual names,
selector CLI output, gate CLI behavior, and missing/failed/cancelled jobs.
The workflow is also checked with actionlint and for dependency cycles.

The expected benefit is less runner work and queue pressure. No new elapsed-time
speedup is claimed before observing hosted runs. General compiler builds now
wait for the existing selector, so its own queue time can affect those builds;
this is the tradeoff for selecting coverage before allocating the matrices.

## The macOS suites on pull requests

Measured on 2026-12-24 (the last 24 hours): this repository started 199 macOS jobs or more, 137 of them for pull
requests; 146 got a runner, for about 22 hours of it, and 51 were cancelled because GitHub had none ("not acquired by
Runner of type hosted"), which fails the gate of a change that has nothing to do with macOS. 277 of the last 279 merged
pull requests started them.

A pull request now runs `macos-suites` only for a change to what is particular to macOS there (`CiScope.macos?`, the
`macos` output): EDG, the JIT (`tools/pathb-jit`, and the Mach-O part of `tools/qbe-as`) and their setup, which the job builds; the arm64 part of `tools/pathb-cg`; the driver's host, linking and freestanding code and
Path B's loader runtime (`MACOS`); the suites the job runs; or a changed line that names macOS in what else it reads
(`MACOS_WORD`, `MACOS_READS`). Replayed over those pull requests that is about one in nine. Every push to main and
manual run has the suites, and the gate accepts their absence from a pull request only.

What this gives up: a change that breaks macOS without being about it (a bash 4 construct, a GNU-only option) is found
on main, not on its pull request. Newer pushes cancel most runs on main, but the macOS legs of 40 of 120 runs finished
in the two days before, about one an hour. Run the workflow by hand on a branch to have them before merging.

## The mrbbc job's cross-target legs

Measured on 2026-12-23 (05:00-10:00 UTC, 239 runs): the runners were saturated the whole time, a job waited a median of
17 minutes for one (53 at the 90th percentile), and the eight legs of the `mrbbc` job took about a third of the CI
workflow's runner minutes. Its value 8 leg ran 35-59 minutes against a 60 minute limit.

The job's matrix is now generated like the `test` job's: `scripts/ci-scope.rb` writes the entries of
`.github/ci-mrbbc-matrix.yml` that apply to the run as the `mrbbc_matrix` output. An entry marked `cross` is a leg for
another target or collector (32-bit Arm, the four Cortex-M4 legs, MMTk). A pull request starts those only when a path
of the `mrbbc_cross` filter changed: the lowerer, the runtime and the fixtures (`tools/mrbbc`, `tests/mrbbc`), mrbc_rb,
the C emitter, Naraku, the MMTk binding and the Lua runtime's MMTk test, and the matrix file. Changes that reach the job
through its wider filter alone (the workflow, QBE and its assembler, the mruby tool, nfcast-rb, the world tools, the
Gemfile) run the host legs, which exercise those inputs; the cross legs would run the same host tools and add the target
only. Pushes to main and manual runs start every leg, and so does a run whose filter or comparison is unavailable.

The full Cortex-M4 suites are for main. Their 513 fixtures each compile a trimmed runtime (about 5 s a fixture), four
legs of 13-20 minutes that were about 15% of the workflow's runner minutes in the sample. The entries are marked
`main_only`, and no pull request starts them. In their place a pull request inside the cross filter runs one leg marked
`pr_only`, the Cortex-M4 smoke leg: the 43 fixtures that depend on the target most (`fiber_*`, `gc_*`, `rterr_fiber*`,
`rterr_int*`: the fibers' context switch, the collector's stack scan, the 32-bit integer paths), about 4 minutes of
tests. A change that breaks another fixture on the Cortex-M4 alone is found by the push to main, not by its pull request.

| Run | Host legs | MMTk, 32-bit Arm | Cortex-M4 |
| --- | --- | --- | --- |
| PR with a path of `mrbbc_cross` | Run | Run | Smoke leg |
| PR with other paths of the `mrbbc` filter only | Run | Left out | Left out |
| Push to main, manual run, no comparison | Run | Run | Four full legs |

The gate checks these legs as it does the `test` job's: with the job selected, every name in `mrbbc_matrix` must have
run as `mrbbc <name>` and concluded `success`, and a run without its job list fails. A leg that the selection left out
is not in the output and is not expected. `tests/ci/scope_check.rb` requires the cross filter to lie inside the mrbbc
filter, the `main_only` and `pr_only` entries to be cross ones, each target with `main_only` entries to have a `pr_only`
one, every suite but MMTk's to run in a host leg, and the value layouts, GC stress and the default layout to be
lowered in host legs.

The value 8 suites are three legs (reader and runtime; lowering, GC stress, C and nfcast-rb; native programs, native
gems and CRuby extensions). The runtime suites of values 4 and 16 run beside value 8's in the first of them: each ends in one
test binary on one core (the native gem test under forced collection with `MRBBC_RC`), which more legs would not shorten.
The lowering suites of values 4 and 16 are a leg.

## Where a job's minutes go

The runners are shared by the open pull requests, so what counts is a run's machine minutes; more legs do not shorten a
queue. A run of all suites took about 680 of them (December 2026), and these parts were repeated or idle, not tests:

- **The mrbbc lowerer.** Each `mrbbc` leg, the worlds job and each driver leg compiled `mrbbc_lower` when the caches of the
  driver's helpers missed (3 to 4 minutes), and the lowering suites compiled it once more. `.github/actions/mrbbc-lower` is now
  its one place: a cache entry keyed on its sources alone, saved right after the build, so that a job of the same run that
  starts later finds it. It is built at `-O1`: 115 s against 270 s here, the same speed on the prelude and on
  `pathb-borrowck.rb`, and the same IR. The driver's helpers are also saved before the tests of their leg, not after.
- **`tests/pathb-borrow/run.sh`** ran its 2,300 checks one at a time (13 to 15 minutes); it now runs one part for each
  processor (3 minutes 15 on four). `SHARD=I SHARDS=N` runs one part.
- **`tests/pathb-jit/host.sh` for RISC-V** spent its time in the linker, which relaxed the whole 65 MB library for each of nine
  programs: 170 s, and 17 s with `--no-relax`.
- **The order of the `mrbc-rb` list** is by measured seconds (`run_parallel.sh` prints them). A new test of more than about
  40 s goes to its place in it.
- **`mrbbc_prelude.rb`** is 218 programs in two value layouts, each a build of the whole prelude (about 8 s, 3 of them the native QBE
  emitter). Its 47 minutes beside the other tests of `mrbc-rb` set the length of the whole run, whatever the order, so it has a leg of its
  own. `--prune-uncalled` does not help, as the prelude makes Symbols at run time.

## Short suites share a leg

A pull request that touches the compiler started 41 jobs, and the runners took about 40 at a time for all of the pull requests:
jobs waited up to 87 minutes for one. A job's setup is only about a minute of that (checkout with submodules is 40 s of it), so
one more suite in a leg saves little if it runs after the others. But most of the short C++ suites run on one core of four, so
they run side by side in one leg (`run_parallel.sh`, which prints each suite's time, and the `SKIP` lines of those that pass):

- The short C++ suites were four legs of 22 minutes in all; the longest of them, `tests/pathb-egraph`, also shares its files
  between processes now (260 s to 118 s with three, the same totals).
- `tests/uop/run.sh` and `run_poly.sh` were three legs of 13 minutes. The programs of `run.sh` stay in one run of it: two runs would
  build the library objects in the same directory at once.
- A suite may join when it works in a temporary directory, and what it builds on first use is renamed into place or locked. The
  profiler's tests share `build/prof` and some measure the machine, so they run alone at the end.
- The long legs (`mrbc-rb`, Path B stage 3) take no more suites: one more there would lengthen the whole run. Stage 3 is three
  legs (translation validation and hosted, the JIT, the other targets with debug information and the vectorizer) and the
  prelude's programs two shards (`MRBBC_PRELUDE_SHARD`): in one leg each they took 47 and 30 minutes of a run whose next
  Linux leg takes 26.

Do not test `matrix.name` in a step's `if:`. The step that restores Chromium for the SYCL leg did, and has not run since the leg
was renamed; it tests the entry's `playwright` key now, and `tests/ci/scope_check.rb` refuses the other form.
