# mrbbc-run: Ruby scripts compiled on first run, cached for the next

`scripts/mrbbc-run SCRIPT [ARGS...]` runs a Ruby script the way `ruby SCRIPT ARGS...` does, but as a native executable. The
first run compiles the script through mrbbc (mruby bytecode, then Path B IR, QBE and the C runtime: `mrbbc-pathb.md`) and keeps
the executable in a per-user cache. Every later run of an unchanged script starts that executable straight from the bash
launcher, with no Ruby process at all. When mrbbc cannot compile the script, it runs under CRuby, and the refusal is
remembered.

This is not a JIT in the usual sense. The whole program is compiled ahead of time on its first run. Nothing is profiled,
specialized or deoptimized while it runs. What it shares with a JIT is the workflow: no build step, and code that is generated
once and then reused.

## Running

```
scripts/mrbbc-run fib.rb 30        # first run: compiles (about a second for a small script), then runs
scripts/mrbbc-run fib.rb 30        # later runs: the cached executable, started from bash
```

| Variable | Meaning |
|---|---|
| `MRBBC_RUN` | `auto` (default): compile when missing or stale, then run. `background`: run under CRuby now and compile in a detached process, so the next run is native. `ruby`: always CRuby. `mrbbc`: the compiled executable or an error (no CRuby fallback). |
| `MRBBC_RUN_CACHE` | The cache directory. Default `${XDG_CACHE_HOME:-~/.cache}/nfcxx-mrbbc-run`. |
| `MRBBC_RUN_VERBOSE=1` | Say on stderr when a build starts, and why a script runs under CRuby. |
| `MRBBC_VALUE` | The value layout (8, 4 or 16; part of the cache key). |
| `RUBY` | The CRuby that runs scripts mrbbc refused. |

Arguments, stdin, stdout, stderr and the exit status pass through. On a small script a cached run takes about 15 ms, against
about 75 ms for CRuby (most of that is CRuby's start).

## The cache

An entry is `CACHE/KEY`. KEY is the SHA-256 of the script's real path, this checkout's path and `MRBBC_VALUE`. The launcher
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
invalid UTF-8 (#2324). `MRBBC_RUN=ruby` is the way out for a script that is affected. `__FILE__` and `$0` name the compiled
program, not the script.

## Possible next steps

- Compile a script together with the files it `require_relative`s. bc2cpp takes several sources in load order already; the
  run mode would follow the requires (Prism) and list them as inputs.
- Run on the mruby VM, as nfcpoly's `ruby` language does, and compile only hot methods with mrbbc, in the way nfcast's C tier
  compiles hot Lua kernels (`ast.md`). That would be a real tiered JIT, and a much larger piece of work.
