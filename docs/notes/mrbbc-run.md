# mrbbc-run: Ruby scripts compiled on first run, cached for the next

`scripts/mrbbc-run SCRIPT [ARGS...]` runs a Ruby script the way `ruby SCRIPT ARGS...` does, but as a native executable. The
first run compiles the script through mrbbc (mruby bytecode, then Path B IR, QBE and the C runtime: `mrbbc-pathb.md`) and keeps
the executable in a per-user cache. Every later run of an unchanged script starts that executable straight from the bash
launcher, with no Ruby process at all. When mrbbc cannot compile the script, it runs under CRuby, and the refusal is
remembered.

When nfcast-rb's host is built (`ruby scripts/nfcast-rb-build.rb`; `nfcast-rb.md`), the first run does not wait for the
native build: it runs the script at once in nfcast-rb, the interpreter of the same Path B IR, while the build goes on in a
detached process. The next run is the native executable's.

The native executable is not a JIT's code in the usual sense. The whole program is compiled ahead of time, once. Nothing is
profiled, specialized or deoptimized while it runs. What it shares with a JIT is the workflow: no build step, and code that is
generated once and then reused. The interpreted first run is closer to a JIT: nfcast-rb switches a long run to compiled code
at function boundaries.

## Running

```
scripts/mrbbc-run fib.rb 30        # first run: interpreted while it compiles (or: compiles, then runs)
scripts/mrbbc-run fib.rb 30        # later runs: the cached executable, started from bash
```

| Variable | Meaning |
|---|---|
| `MRBBC_RUN` | `auto` (default): the executable when it is up to date. Otherwise, with the nfcast-rb host, run in nfcast-rb now and compile in a detached process; without it, compile, then run. `background`: as `auto`, but without the host run under CRuby now (and compile in the background). `interp`: always nfcast-rb, building its host first when it is missing or stale (and the executable in the background, as `auto`). `ruby`: always CRuby. `mrbbc`: the compiled executable or an error (no CRuby fallback). |
| `MRBBC_RUN_CACHE` | The cache directory. Default `${XDG_CACHE_HOME:-~/.cache}/nfcxx-mrbbc-run`. |
| `MRBBC_RUN_NFCAST_RB` | The nfcast-rb host. Default `build/nfcast-rb/nfcast-rb`. |
| `MRBBC_RUN_VERBOSE=1` | Say on stderr when a build starts, when a run is interpreted, and why a script runs under CRuby or not in nfcast-rb. |
| `MRBBC_BACKEND` | `qbe` (default: the code generator behind the QBE IL, `scripts/mrbbc-codegen`) or `c`: the program is emitted as C (`scripts/pathb-c-emit.rb`) and compiled by `$CC` with `MRBBC_C_CFLAGS` (default `-O2`). The code is faster and the first run slower: the battle simulator (`tools/battlesim/rpg2k.rb`) runs 69 % more battles per second with gcc 13. Part of the cache key; `MRBBC_FRAME_REGS` is QBE's only. |
| `MRBBC_VALUE` | The value layout (8, 4 or 16; part of the cache key). nfcast-rb runs value 8 only. |
| `NFCAST_RB_CACHE` | nfcast-rb's own cache of compiled code. Default `CACHE/nfcast-rb`. nfcast-rb's other variables (`NFCAST_RB_TIER`, ...) pass through. |
| `RUBY` | The CRuby that runs scripts mrbbc refused. |

Arguments, stdin, stdout, stderr and the exit status pass through, whichever runs the script. `$0` is the script as the
command line names it, as with CRuby: the launcher execs the executable with that name as its `argv[0]`, and gives it to
nfcast-rb (`--progname`). On a small script a cached run takes about 15 ms, against about 75 ms for CRuby (most of that is
CRuby's start).

## The first run in nfcast-rb

On a missing or stale executable, `auto` and `background` take this path when the host is usable:

1. Start the native build (`--build-only`) in a detached process, as `background` always did.
2. Make the script's IR in the entry (`program.ir`), in a child (`--ir-only`). The child does what the build's first step
   does, `ScriptWorldMrbbcBuild.lower_ir`: bc2cpp's mrbbc backend, mrbc_rb, then `mrbbc_lower` with the build's gems. So the
   interpreter and the executable run the same IR. The eval precheck runs first. A script refused there, or by the
   lowering, runs under CRuby, as it would after the build.
3. Ask the host whether it takes the IR (`nfcast-rb --check`). The interpreter may not implement every construct of the IR
   the lowering makes. When it does not, the run goes on as without the host: `auto` waits for the build, `background`
   runs CRuby.
4. Exec the host on the IR. Its own tier (`NFCAST_RB_TIER=background`, `nfcast-rb.md`) compiles the IR into a shared object
   behind a long run and switches to it, so a long first run does not stay interpreted.

The build keeps its IR as `program.ir` beside `program`, so `MRBBC_RUN=interp` on an up-to-date entry interprets exactly what
the executable was built from.

The host is usable when it is built and its stamp is up to date. `scripts/nfcast-rb-build.rb` writes `nfcast-rb.stamp` beside
it, the same kind of stamp as the executables': its sources, the runtime's C files, the Onigmo archive, and a digest of their
contents and of the compilers and flags. `auto` and `background` never build a host that was never built: a build takes
15 to 30 seconds, more than the run it would save. A host that was built and has gone stale (the runtime changed) is rebuilt
in a detached process, for the next run; meanwhile the run does as without the host. `MRBBC_RUN=interp` builds a missing or
stale host before it runs.

On a small script, the steps of an interpreted first run take about 0.85 s on their own: 0.7 s for the IR step (Ruby, bundler
and the lowering), 0.14 s for mrbc-run's own Ruby, a few milliseconds for the check and the interpreter's start. The native
build runs beside them, so the first run competes with it for the processor. One measurement on a busy 4-core machine: 1.5 s
for the interpreted first run, 2.4 s for a first run that compiles first, 0.1 s for CRuby. The gain grows with the build: the
lowering grows little with the script, the native build more.

## The cache

An entry is `CACHE/KEY`. KEY is the SHA-256 of the script's real path, this checkout's path, `MRBBC_VALUE` and, when it is not `qbe`, `MRBBC_BACKEND`. The launcher
(`scripts/mrbbc-run`) and `scripts/mrbbc-run.rb` compute the same key. An entry holds:

- `program`: the executable;
- `program.stamp`: the stamp of the driver's compiled helpers (`scripts/nfcxx-mrbbc.rb`), listing every file the build read
  and a digest of their contents and of the build's settings (compiler and version, flags, QBE, lowerer);
- `build.log`: the last build's output;
- `refused`, when mrbbc could not compile the script. `program` is then a two-line shell script that runs the script under
  CRuby, with the same stamp, so the refusal holds until an input changes.

Freshness follows the helpers' two-step rule:

1. **Fast path, in bash.** `scripts/nfcxx-mrbbc-fresh.sh` checks that no input the stamp lists is newer than `program`. If
   none is, the launcher execs `program`.
2. **Slow path, in Ruby.** `scripts/mrbbc-run.rb` compares the stamp's digest with the inputs' current contents. A match (a
   touch, a checkout) only refreshes `program`'s time. Anything else rebuilds.

The inputs are the script itself, the compiler's Ruby files, the runtime's C sources and headers, the QBE and lowerer
executables, `Gemfile.lock`, and the run mode's own scripts. Changing mrbbc therefore invalidates every entry.

An entry also holds `program.ir`, the IR the program was built from (or that an interpreted run made), and `ir.log` and
`check.log`, the last IR step's and the host check's output.

The cache directory and its entries are created 0700. A directory owned by another user, or one others can write to, is not
used: its executables would be run. The script then runs under CRuby, or the run fails with `MRBBC_RUN=mrbbc`. Builds of one
entry take a lock (`.lock`), so concurrent first runs build once. Nothing cleans the cache. Deleting it is always safe.

## What compiles

What mrbbc compiles. mrbbc compiles a closed world, so a script that needs more than that is refused at build time and runs
under CRuby:

- methods defined in other files (`require_relative` of a file of the script's own): the script is compiled alone;
- `eval`, and `class_eval`, `module_eval` or `instance_eval` given a String. mrbbc compiles these into a call that raises
  `NotImplementedError` when it runs, which keeps a large program compiling when it never takes that path. A run mode can't
  fall back once the program has started, so `scripts/mrbbc-run.rb` scans the script (Prism) and refuses one that names any of
  them before the build.

Libraries the runtime implements work after a plain `require`, for example `set`, `json` and `optparse`.

Some differences from CRuby remain where the runtime differs. One example: how `inspect` escapes control characters in
invalid UTF-8 (#2324). `MRBBC_RUN=ruby` is the way out for a script that is affected. `__FILE__` is the script's real path,
where CRuby's is the path as given. `$0` is the name as given, except for a script that runs under CRuby because mrbbc refused
it: the remembered refusal runs it by its real path.

## Possible next steps

- Compile a script together with the files it `require_relative`s. bc2cpp takes several sources in load order already; the
  run mode would follow the requires (Prism) and list them as inputs.
- Reuse the foreground's IR in the native build, which now lowers the script a second time. The build records the files its
  lowering loads for the stamp, so it would need that list from the IR step.
- Make the IR step cheaper. It starts Ruby, bundler and bc2cpp each time an interpreted first run happens; a resident
  process, or the native `mrbc_rb`, would leave the first run little more than the interpreter's start.
