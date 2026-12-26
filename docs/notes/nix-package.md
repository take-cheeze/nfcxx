# nfcxx as a Nix package, and a stdenv that builds with it

`flake.nix` has the compiler and `nfcxxStdenv`, nixpkgs' stdenv with `CC=nfcc` and `CXX=nfcxx`. It works with stock Nix and with
`nfcxx nix` (`docs/notes/nix.md`). x86-64 Linux only.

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

`nix/package.nix` builds both EDG front ends and the C++ tools (`qbe-as`, `pathb-cg`, `cuda-rewrite`, `weak-symbols`) in place, in
`$out/share/nfcxx`, because the front ends hold the paths of their tables. It takes about five minutes on four cores.

- **Sources.** A flake's source has no submodules, and EDG's has gigabytes of tests, so `nix/pins.json` has the revisions of `3rd/edg` (a
  sparse checkout) and SoftFloat with their hashes. After a submodule moved: `ruby scripts/nix-pins.rb`, which reads the checkouts
  here and needs no Nix. CI checks the revisions (`--check`), and `setup-edg.sh` and
  `setup-pathb.sh` say so when `3rd/edg` is at another one.
- **Not in it:** the driver's compiled helpers (their scripts run under Ruby), and the tools of CUDA, SYCL, freestanding targets and `nfcxx nix`. A
  command that needs one says that it cannot be built.

`nix/checks.nix` has packages of nixpkgs that are built with `nfcxxStdenv` and run their own tests: `nix flake check`.
They are C++ (tinyxml-2, pugixml, fmt, snappy, jsoncpp, leveldb) and C with autotools (expat). Known not to build:

- yaml-cpp 0.9.0: its `dragonbox.h` defines a static member with `constexpr decltype(...)`, which EDG does not take for the declared type.
- double-conversion 3.4.0: the library builds, but EDG needs more than the driver's limit of 300 s for two test files of large tables
  (`gay-precision.cc`, `gay-shortest.cc`).
`tests/nix-package/run.sh` builds all of it with `nfcxx nix`, or with the Nix that `NIX` names (CI does both), and builds a program twice.
Tried with Nix 2.18.1 and 2.34.6: the derivations have the same paths as with `nfcxx nix`, and the package's output is the same to the bit.
