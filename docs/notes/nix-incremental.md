# Incremental builds in Nix: `nfcxxIncremental`

A Nix derivation is built whole: after a change to one source, all of a package is compiled again. `nfcxxIncremental` (`nix/incremental/`, in the
overlay of `flake.nix`) makes derivations of a package's compiles, so that only those that read a changed file run again. The package itself
stays as it is, whatever its build system.

```nix
pkgs.nfcxxIncremental { } (pkgs.nfcxxStdenv.mkDerivation { name = "prog"; src = ./.; })
pkgs.nfcxxIncremental { units = 128; } (pkgs.fmt.override { stdenv = pkgs.nfcxxStdenv; })
```

It needs the experimental feature `ca-derivations` (`--extra-experimental-features ca-derivations`, or `experimental-features` in nix.conf).
Test: `tests/nix-package/incremental.sh`, with `nfcxx nix` or, by `NIX`, another Nix (2.18.1 and 2.34.6 pass).

## How it is done

1. **The plan**: the package's own derivation up to its build phase. Its configured build directory is the output `tree`. Then the build phase
   runs with `nix/incremental/units.rb` in place of the compilers: a compile is not run but written down, with its command, its
   environment and the files of the build directory that it reads, and gets an empty object. These *units* are shared out by the name of their
   source among the outputs `unit0`, `unit1`, ... (64; `units`). The plan is content-addressed: an output in which nothing has changed
   is the same store path as before.
2. **The units**: a derivation for each of these outputs, which compiles its units. The build directory has their files and no others. As the
   path of an unchanged output is the same, so is the derivation, and nothing is built.
3. **The package**: starts with `tree` in place of its phases before the build, and runs the others as ever: build, check, install. A compile
   whose command, environment and files are those of a unit takes its object. Any other is run there.

So a change costs one configure, the listing of all headers, the groups that the change is in, and linking, checking and installing.

| Build with tests, 4 cores | Ordinary | First incremental | After a change | Compiled again |
| --- | ---: | ---: | ---: | ---: |
| fmt 12.2.1, `src/os.cc` | 194 s | 183 s | 28 s | 6 of 51 |
| leveldb 1.23, `db/db_impl.cc` | 40 s | not timed | 23 s | 3 of 39 |
| leveldb 1.23, the header `db/log_format.h` | 40 s | not timed | 31 s | 14 of 39 |

(One run each, with 32 `units`. 10 s of leveldb's time are its configure.)

A change in one source compiles its group: with 64 of them and 640 sources, ten. More `units` are finer, and each costs a small derivation.

## What makes it safe

The last build never trusts a unit's name: it compares the hash of each file that the unit read with the file that is there. A unit is only a saving,
so whatever is not understood is left to the package's build, which also reports a source's errors. That is so for:

- a command, environment or file that names one of the package's outputs (`-DPREFIX="$out"`): the plan's are others
- a file that the build itself makes with a program of its own (the plan has no programs), and what includes it
- `-gsplit-dwarf`, coverage, profiles, modules, response files, `.incbin`, `#embed`, `__TIMESTAMP__`, links among the sources
- a compile that fails on the listed files alone

Headers are listed by the host's compiler, with and without `__EDG__`. `__has_include("x.h")` counts as a use of `x.h`, whether it is there or not.

When a phase before the build writes to an output, the package runs all of its phases itself.

The log says what was taken: `nfcxx units: 39 taken, 0 compiled here`, and the plan's why a compile is no unit.

## Why not dynamic derivations

A derivation that is made by a build (`builtins.outputOf`, `docs/notes/nix.md`) can only refer to derivations that are in the store already. One for each source
would need `recursive-nix`, by which a builder adds them; `nfcxx nix` does not have it. A fixed number of content-addressed outputs gives the same
cutoff with one experimental feature, and evaluation does not need to know the sources.

## Limits

- The package has to be one of `nfcxxStdenv`, and to use its phases: one with a `buildCommand` or `phases` of its own does not work.
- The build directory's path is in objects (`-g`), so the plan and the units need the same one, as in Nix's sandbox (`/build`). Without a sandbox nothing
  is taken.
