# Haskell (MicroHs) inputs: experimental

Status: **experimental.** `nfcc Main.hs -o prog` (or `nfcxx`, with C++ sources on the same line) builds a Haskell program:
MicroHs translates it to C and nfcc compiles that C and MicroHs's C runtime through its own pipeline (Path B and QBE by
default, or the gcc backend). The setup installs `containers`, `mtl` and `transformers` from Hackage next to MicroHs's
`base` (which carries `bytestring`, `text`, `deepseq`, `directory`, `stm` and others). `tests/hs/run.sh` (13 cases) passes on
both backends with no fallback to gcc. All 127 programs of MicroHs's own test list build and
print their reference output on strict Path B (section 4).

## 1. Why MicroHs

[MicroHs](https://github.com/augustss/MicroHs) (Lennart Augustsson, Apache 2.0) compiles Haskell 2010 and many GHC
extensions (type classes with superclasses and defaults, `deriving`, records, GADTs, multi-parameter classes, `do`,
exceptions, the FFI) to combinator code that a C runtime evaluates. Two properties make it a frontend for nfcc:

- **Its output is C.** `mhs -o X.c` writes the program as a C array of combinator code and a table of the C functions it
  imports. The runtime (`src/runtime/eval.c`, about 10 000 lines of C99, and `main.c`) is plain C as well. So every line of
  the built program, apart from libc, goes through nfcc's front end and back end.
- **It bootstraps from C.** MicroHs ships its own compiler translated to C (`generated/mhs.c`), so building it needs only a C
  compiler, not GHC. GHC itself no longer emits C except as an unregisterised build.

The price is speed: combinator reduction is an interpreter, an order of magnitude or more slower than GHC's native code.

## 2. Pipeline

```
Main.hs (+ the modules it imports) --mhs -q -tenvironment -a -a PKGDIR -i DIR-of-Main.hs -o REC/a.out
    (CC=scripts/nfcc-hs-record.rb: records mhs's C command, keeps the program's C)--> Main.c + the record
Main.c + -I DIR-of-Main.hs + the packages' -I and -D + -I runtime -I runtime/unix --nfcc (Path B or gcc)--> object
the packages' cbits/*.c --nfcc--> objects
link: objects + build/microhs/rts/BACKEND/libmhsrts.a (eval.c, main.c, built by nfcc) + the packages' link options + -lm
```

- `scripts/setup-microhs.sh` shallow-clones augustss/MicroHs at the pinned tag v0.17.8.0 (`703ae62`) into
  `build/microhs-src`, builds `mhs`, `mcabal` and `cpphs` there with the host `cc`, and runs MicroHs's `make install` with
  `HOME=build/microhs/home`, so the install lands in `build/microhs/home/.mcabal` and nothing is written to the real home.
  `MICROHS_SRC=DIR` uses a checkout instead of the clone; `MICROHS_REPO=URL` names another remote. The pin is not a submodule.
- The installed `mhs` loads its library as precompiled packages from the package directory (`PKGDIR`,
  `.mcabal/mhs-0.17.8.0`): 0.7 s to translate a small program, 1.3 s for one that uses `containers` and `mtl`. The driver
  passes `-a -aPKGDIR` (clear the package path, then name the install's), so a user's own `~/.mcabal` is not read.
- **Packages** (section 5): the setup then fetches pinned tarballs from Hackage into `build/microhs/pkgsrc` and installs each
  with `mcabal install` in its directory, dependencies first: `ghc-compat-0.5.11.0 array-mhs-0.5.8.1 containers-0.8.1
  transformers-0.6.3.0 mtl-2.3.2 cpu-0.1.2` (`MICROHS_PACKAGES` replaces the list; `cpu` is there as a package with C
  sources). `scripts/setup-microhs.sh NAME-VERSION...` installs
  more packages into the same directory.
- The step is `scripts/nfcc-hs.rb`, called from `scripts/nfcc.rb` and from `scripts/nfcxx.rb` before the rest of either
  driver: a `.hs` input is replaced by its translation in a temporary directory (same basename, so `-c` without `-o` still
  writes `Main.o`); the source's directory and the runtime's include directories are added (the translation `#include`s the
  headers that `foreign import ccall "f.h f"` names, which sit next to the source); and a link gets the runtime archive and
  `-lm`. The rest of the driver sees a C compile.
- **mhs's own C command.** mhs is not asked for a `.c` file (`-o X.c`), which would leave out what the program's packages
  need from C. It builds an executable, with MicroHs's `environment` target, whose C compiler is `$CC`; the driver sets `CC`
  to `scripts/nfcc-hs-record.rb`, which compiles nothing: it writes the command mhs gave it to a record and copies the
  program's C before mhs removes it. From the record the driver takes the packages' `include/` directories, `-D__MHS__` and
  `-optc` options (to the compile), their `cbits/*.c` files (as more inputs), and their link options and `-optl` (to the
  link); it leaves out the runtime's own files and `-o`. So the C pieces are exactly what mhs's own build would compile, and
  nfcc compiles them. The program's C is the same as with `-o X.c` (mhs writes the same text either way).
- The runtime archive is built on first use, per `NFCXX_BACKEND` value (`default` when unset), by nfcc itself, with
  `-O2 -DWANT_LZMA=0`; it is rebuilt when the installed `mhs` is newer. The first build takes about 40 s (most of it `eval.c` on Path B),
  later builds about 4 s for a small program (0.7 s translation, the rest compiling the 130 KB combinator array).
- The imported modules are found next to the Main module (`-i DIR`), as GHC finds them under the current directory.

Options of the step (removed before the rest of nfcc sees the command):

| Option | Meaning |
|---|---|
| `-Xmhs OPT` | pass `OPT` to mhs, e.g. `-Xmhs -iDIR` (more module directories), `-Xmhs -XCPP` |
| (input) | a `.hs` or literate `.lhs` Main module |
| `--hs-runtime` | link MicroHs's runtime with no `.hs` input on the line: the link of an object made by `nfcc -c Main.hs` |

`NFCC_HS_VERBOSE=1` prints the mhs command.

## 3. Path B and the runtime

`eval.c` compiles on Path B with `NFCXX_PATHB_FALLBACK=none` (no unit is gcc's), after one change of configuration:
**LZMA is off** (`-DWANT_LZMA=0`). MicroHs's LZMA encoder (`lzma.h`, included by `eval.c`) has an SSE4.1 match-finder routine,
`LzFind_SaturSub_128`, over `__m128i`; Path B has no 128-bit vector types and refuses the unit
(`pathb-ssa-build: not emitted: LzFind_SaturSub_128: type (unsupported-type 16)`). LZMA is used only for compressed
combinator files (`mhs -z`) and the `add_lzma_*` primitives, not by a program translated with `-o X.c`.

As a whole-program check, MicroHs's compiler itself (`generated/mhs.c` with the runtime) was built by nfcc on the gcc backend;
the result translates `Hello.hs` to the same C, byte for byte, as the `cc`-built `bin/mhs`.

## 4. MicroHs's test suite through nfcc

`tests/all.tests` of MicroHs at the pin (the programs MicroHs's `Tools/Tester.hs` runs), each built with
`NFCXX_BACKEND=pathb nfcc ./NAME.hs -o NAME` (strict Path B: no unit is gcc's) and its standard output, with the test's
standard input, compared with the reference.

**127 of 127 programs pass.** The list has 128 rows; the last one (`-  itest.ref - itest.in --stdin -q`) checks MicroHs's
interactive mode, not a program, and was not run. Two programs needed driver fixes found by the sweep: `Lit` is a literate
`.lhs` source (now taken: mhs unliterates a file only when it finds it by module name, which also requires the module to be
named after the file, so the driver unliterates a literate Main module itself, keeping lines and columns; imported `.lhs`
modules are mhs's), and `Catch` compares error messages that print the source path, so the sweep names sources `./NAME.hs` as MicroHs's
tester does.

After the move to the installed MicroHs and its precompiled packages (section 2), the sweep was run again on both backends:
**127 of 127 pass on strict Path B and 127 of 127 on gcc.** After the move to mhs's own C command (section 2), Path B was
run once more: 127 of 127.

The other targets of MicroHs's `tests/Makefile` (`errtest`, the FFI targets with their own C files, cpphs, the cache tests) were
not run.

## 5. Packages

MicroHs's `make install` installs `base` with the packages MicroHs keeps in its own `lib/` (`bytestring`, `text`, `deepseq`,
`directory`, `hashable`, `process`, `stm`, `integer-logarithms`). Other packages come from Hackage through `mcabal`, MicroHs's
cabal. Two things decide how the setup uses it:

- **No Stackage.** `mcabal install PKG`, `mcabal update` and `mcabal install --git=URL` resolve versions through a Stackage
  snapshot (`stackage-haddock.haskell.org`), which this environment's network refuses; `hackage.haskell.org` and GitHub are
  allowed. So the setup downloads each tarball from Hackage, or clones the repository, itself and runs `mcabal install` inside
  the package directory, which builds the package in place and needs no snapshot.
- **Dependencies from mcabal's report.** When that install stops with `dependency not installed: DEP`, the setup installs
  `DEP` and tries again, to any depth. `DEP` comes from git when MicroHs's own `Makefile.packages` (at the pin) installs it
  from a repository (19 packages: forks for MicroHs such as `dlist` and `bimap` on branch `mhs`, or heads newer than the Hackage
  release, such as `binary`), else as its newest Hackage version. Version bounds are not solved: the version chosen has to
  build. For example `scripts/setup-microhs.sh these` installs `binary` (git), `assoc` and `foldable1-classes-compat` before
  `these-1.2.1`, and a program using `Data.These` and `Data.Binary` builds and runs through nfcc. A git source is the
  repository's head when the setup runs, not a pinned commit.
- **MicroHs's renames.** `mcabal` adds `ghc-compat` to every package built with mhs, and rewrites some dependencies to MicroHs
  forks: `containers` depends on `array`, which `mcabal` changes to `array-mhs` (also on Hackage). Both are in the default list.

These install and are checked by `tests/hs/run.sh` case 9 (`Data.Map.Strict`, `Data.Set`, `Control.Monad.State`, `Data.Text`).
MicroHs's `Makefile.packages` lists about 90 packages its author builds; any of them can be tried with
`scripts/setup-microhs.sh PKG`, where `PKG` is `NAME-VERSION`, `NAME`, or `NAME=git+URL[#BRANCH]`. Not every package builds
with MicroHs: `random-1.3.1` and `random-1.2.1.3` stop with errors in MicroHs's type checker (an undefined `ByteArray`, a kind
mismatch), which is MicroHs's coverage of GHC's extensions, not the driver's.

**Packages with C sources.** mcabal installs a package's `c-sources` into the package directory as `cbits/` (and its
`include-dirs` as `include/`), and mhs adds `cbits/*.c` of every package the program uses to its C command. The driver takes
them from that command (section 2), so they are compiled by nfcc with the program. `tests/hs/run.sh` case 11 checks it with
`cpu-0.1.2`, whose `System.Cpuid` calls `cpuid` in `cbits/cpuid.c`; before, the link failed with `undefined reference to
'cpuid'`. A `-c` compile of such a program is refused: its package C files cannot go into the one object `-c` writes.

## 6. Limits

- **One Main module per command.** The translation is of a whole program, so two `.hs` inputs are refused; the other modules
  are found by import. Separate compilation of Haskell modules into separate objects is not possible with MicroHs's C output.
- **C++ through the FFI.** `nfcxx Main.hs part.cpp -o prog` builds both, and `nfcxx -c` works on either (the link of the
  objects takes `--hs-runtime`). The FFI calls C functions, so what Haskell calls in C++ must be `extern "C"`.
- **Packages** are installed only through the setup (section 5). Missing dependencies are installed, but version bounds are
  not solved, and git sources are not pinned. A program whose packages have C sources is built in one command, not with `-c`.
- The runtime is built with `-O2` whatever the command's options; `-fsanitize=` and `-m` options of the command reach the
  program's C, not the runtime archive.
- A `foreign import ccall "f"` without a header leaves `f` undeclared in the translation, and the front end warns about an
  implicit declaration; `foreign import ccall "f.h f"` includes the header, as with MicroHs's own build.
- Error messages from mhs name the `.hs` sources (for a literate Main module, its unliterated copy in the temporary directory,
  at the `.lhs` file's line and column); a C diagnostic in the translation (unexpected) names the temporary file.
