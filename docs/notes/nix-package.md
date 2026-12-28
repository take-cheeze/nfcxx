# nfcxx as a Nix package, and a stdenv that builds with it

`flake.nix` has the compiler and `nfcxxStdenv`, nixpkgs' stdenv with `CC=nfcc` and `CXX=nfcxx`. It works with stock Nix and with
`nfcxx nix` (`docs/notes/nix.md`). x86-64 and arm64 Linux.

```
nix build github:take-cheeze/nfcxx          # ./result/bin/nfcxx, ./result/bin/nfcc
nix develop github:take-cheeze/nfcxx        # a shell with CC=nfcc CXX=nfcxx
```

In another flake:

```nix
{
  inputs.nfcxx.url = "github:take-cheeze/nfcxx";
  outputs = { nixpkgs, nfcxx, ... }:
    let pkgs = nixpkgs.legacyPackages.x86_64-linux.extend nfcxx.overlays.default; in {
      packages.x86_64-linux.default = pkgs.nfcxxStdenv.mkDerivation { name = "prog"; src = ./.; };
      packages.x86_64-linux.fmt = pkgs.fmt.override { stdenv = pkgs.nfcxxStdenv; };   # a package of nixpkgs
    };
}
```

## The stdenv

`nix/hook.sh`, a setup hook, sets after all other hooks:

- `CC` and `CXX`. Make, CMake, Meson and configure scripts follow them; a package that calls `gcc` by name gets gcc. nixpkgs' wrapped gcc
  is still on `PATH`: nfcxx takes the include directories (those of `buildInputs` too) from it and links with it, so run paths, the
  dynamic loader and the linker's hardening flags are nixpkgs'.
- `NFCXX_PATHB_FALLBACK=none`: a program that nfcxx's own back end does not build is an error. `NFCXX_PATHB_FALLBACK = "";` in the
  derivation allows the gcc backend.
- `NFCXX_PREFIX_MAP`: `__FILE__` of a header has no store hash in it, as with nixpkgs' patched gcc. Otherwise an assertion in a header of
  libstdc++ makes gcc a run-time dependency of the program.

The compiler flags of nixpkgs' hardening (`_FORTIFY_SOURCE`, stack protector, ...) are those of its gcc wrapper, so they do not apply to
code that Path B compiles.

`nix build --rebuild` gives the same output: `docs/notes/reproducible.md`.

`nfcxxIncremental { } PACKAGE` compiles only what a change needs: `docs/notes/nix-incremental.md`.

## The package

`nix/package.nix` puts together the driver's files and three derivations of `nix/stages.nix`: the two EDG front ends and the C++ tools (`qbe-as`,
`pathb-cg`, `cuda-rewrite`, `weak-symbols`). Those take about four minutes on four cores, the rest 17 seconds. They are built in place, in
`$out/share/nfcxx`, because the front ends hold the paths of their tables.

- **Sources.** A flake's source has no submodules, and EDG's has gigabytes of tests, so `nix/pins.json` has the revisions of `3rd/edg` (a
  sparse checkout) and SoftFloat with their hashes. After a submodule moved: `ruby scripts/nix-pins.rb`, which reads the checkouts
  here and needs no Nix. CI checks the revisions (`--check`), and `setup-edg.sh` and
  `setup-pathb.sh` say so when `3rd/edg` is at another one.
- **`nfcxx nix`** is in it: a stage builds `nfcnix` from the archives that `nix/pins.json` names (those of `scripts/setup-{sqlite,zstd,curl}.rb`),
  and the package has a copy beside the scripts that it runs. `nfcxxHost`, the compiler of `nfcxxStdenv`, does not have it. Installed in the host's
  `/nix/store` and used with another store, it needs a kernel that mounts overlayfs in a user namespace (5.11) for its Ruby parts.
- **Not in it:** the driver's compiled helpers (their scripts run under Ruby), and the tools of CUDA, SYCL and freestanding targets. A
  command that needs one says that it cannot be built.

### Caching

Nix builds a derivation again when anything that it is made from has changed, whether the result would differ or not. That the output is the same to the
bit does not help by itself: what counts is how few files each derivation is made from. Of the 298 commits on main from 2026-12-19 to 12-26, these changed:

| Derivation | As one package | Now |
| --- | ---: | ---: |
| EDG's front end | 61% | 2% |
| Path B's front end | 61% | 10% |
| the C++ tools | 61% | 4% |
| `nfcxx` (17 s) | 61% | 61% |
| `nfcxxHost`, and with it every package of `nfcxxStdenv` | 61% | 26% |

`nfcxxStdenv` uses `nfcxxHost`, the package without the scripts and libraries of other targets and languages (the lists in
`nix/other-targets.json`). A file that no list has is in it, so a new script is at worst built with too often. `tests/driver-nix-host` compiles with only
those files, without Nix, for the case that the driver begins to use one that a list has. `scripts/nfcxx-mrbbc.rb`, which lists the compiled helpers of all targets, is
`nix/no-helpers.rb` there. `tests/nix-package/caching.sh` edits files and compares the
derivations.

What is left is the compiler itself: after a change in `scripts/pathb-ssa.rb` every object could be another one, and Nix compiles all of them again. For
a change in a package's own sources there is `nfcxxIncremental` (`docs/notes/nix-incremental.md`).

Most often no object is another one: of eleven commits that changed the code generator or the driver, ten gave the same 14 objects (of yaml-cpp and
double-conversion, `-O2`) as the commit before them, and one gave 13 others. But Nix can only know that by compiling, as the compiler is an input of
everything that it compiles. Derivations that are addressed by their contents (`__contentAddressed`) would save
what comes after the compiles, and not here: a package's link, its tests and the packages that depend on it have the compiler as an input too. They do
save what is built without `nfcxxStdenv` from such a package. Who uses the overlay from a locked flake gets another compiler only with
`nfcxx nix flake update`.

The driver's own `--cache` finds an object by the hash of what it is compiled from, but it needs a directory that builds share, which Nix's
sandbox does not have (`extra-sandbox-paths` would give it one, and make the build depend on it). It has all of `scripts/` in its key too.

To share the results between machines: `nfcxx nix copy --to file://DIR` (or `s3://`, `ssh://`) and `substituters`. CI does so for the front ends, the tools
and the packages of `nix/checks.nix`: one that is built from the same as before comes from there, tested already.

`nix/checks.nix` has packages of nixpkgs that are built with `nfcxxStdenv` and run their own tests: `nix flake check`.
They are C++ (tinyxml-2, pugixml, fmt, snappy, jsoncpp, leveldb, yaml-cpp, double-conversion, rapidfuzz-cpp, graphite2, ninja) and C with autotools (expat).

`tests/nix-package/run.sh` builds all of it with `nfcxx nix`, or with the Nix that `NIX` names (CI does both), and builds a program twice.
Tried with Nix 2.18.1 and 2.34.6: the derivations have the same paths as with `nfcxx nix`, and the package's output is the same to the bit.
