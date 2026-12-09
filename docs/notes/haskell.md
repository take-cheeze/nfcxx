# Haskell (MicroHs) inputs: experimental

Status: **experimental.** `nfcc Main.hs -o prog` builds a Haskell program: MicroHs translates it to C and nfcc compiles that C
and MicroHs's C runtime through its own pipeline (Path B and QBE by default, or the gcc backend). `tests/hs/run.sh`
(8 cases) passes on both backends with no fallback to gcc. All 127 programs of MicroHs's own test list build and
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
Main.hs (+ the modules it imports) --mhs -q -CR build/microhs/mhscache -i DIR-of-Main.hs -o TMP/Main.c--> Main.c
Main.c + -I runtime -I runtime/unix --nfcc (Path B or gcc)--> object
link: objects + build/microhs/rts/BACKEND/libmhsrts.a (eval.c, main.c, built by nfcc) + -lm --> prog
```

- `scripts/setup-microhs.sh` shallow-clones augustss/MicroHs at the pinned tag v0.17.8.0 (`703ae62`) into
  `build/microhs-src` and builds `bin/mhs` there with the host `cc` (MicroHs's own Makefile target). `MICROHS_SRC=DIR` uses a
  checkout instead of the clone; `MICROHS_REPO=URL` names another remote. The pin is not a submodule.
- The setup also writes `build/microhs/mhscache`, MicroHs's compilation cache of its whole library (`mhs -CW AllOfLib`). The
  driver reads it only (`-CR`), so parallel builds do not race on it. Without it every program recompiles the library from
  source: 14 s per translation instead of 0.7 s on this machine, with the same C output (checked byte for byte).
- The step is `scripts/nfcc-hs.rb`, called from `scripts/nfcc.rb` before the rest of the driver: a `.hs` input is replaced
  by its translation in a temporary directory (same basename, so `-c` without `-o` still writes `Main.o`), the runtime's
  include directories are added, and a link gets the runtime archive and `-lm`. The rest of nfcc sees a C compile.
- The runtime archive is built on first use, per `NFCXX_BACKEND` value (`default` when unset), by nfcc itself, with
  `-O2 -DWANT_LZMA=0`; it is rebuilt when `bin/mhs` is newer. The first build takes about 40 s (most of it `eval.c` on Path B),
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
tester does. The sweep was not run on the gcc backend; `tests/hs/run.sh` is.

The other targets of MicroHs's `tests/Makefile` (`errtest`, the FFI targets with their own C files, cpphs, the cache tests) were
not run.

## 5. Limits

- **One Main module per command.** The translation is of a whole program, so two `.hs` inputs are refused; the other modules
  are found by import. Separate compilation of Haskell modules into separate objects is not possible with MicroHs's C output.
- **Only `nfcc`.** `nfcxx` does not take `.hs` inputs. C++ code can still be linked with a Haskell program: build the C++
  objects with `nfcxx -c` and pass them to the `nfcc` link of the program (the FFI calls them as C functions, so they must be
  `extern "C"`).
- **Packages.** Only MicroHs's `base` (its `lib/`) is available. `containers` (`Data.Map`), `mtl` and other packages are not
  installed by the setup.
- The runtime is built with `-O2` whatever the command's options; `-fsanitize=` and `-m` options of the command reach the
  program's C, not the runtime archive.
- A `foreign import ccall "f"` without a header leaves `f` undeclared in the translation, and the front end warns about an
  implicit declaration; `foreign import ccall "f.h f"` includes the header, as with MicroHs's own build.
- Error messages from mhs name the `.hs` sources (for a literate Main module, its unliterated copy in the temporary directory,
  at the `.lhs` file's line and column); a C diagnostic in the translation (unexpected) names the temporary file.
