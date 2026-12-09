# Self-hosting the build

This note covers only the build itself: the compiler stack, its sources and the host tools. It does
not cover CI, code review or hosting of the repository.

## What the build fetches

Only the setup scripts reach the network, through git submodules (and, for mruby, one pinned shallow fetch):

| Script | Fetches | Pinned to |
| --- | --- | --- |
| `scripts/setup-edg.sh`, `scripts/setup-pathb.sh` | `3rd/edg` (`https://github.com/edgcpp/compiler`, shallow) | the submodule commit |
| `scripts/setup-mruby.sh` | `mruby/mruby` at tag 4.0.0 (`831da26b`), shallow, into `build/mruby-tool/src` | the commit |
| `scripts/setup-qbe.sh` | `3rd/qbe` (`take-cheeze/qbe`, a daily mirror of `c9x.me/git/qbe.git`) and `3rd/cproc` (`take-cheeze/cproc`, a fork of `michaelforney/cproc`, branch `nfcxx-asan-combined`, the pin) | the submodule commits |

The EDG CMake files do not fetch anything (no `FetchContent`, `ExternalProject` or downloads). After a
checkout with submodules initialised, the build runs without network access.

Some inputs are used only by the tests, not by the build:

- tinyxml2, doctest, Lua and mruby are cloned by `tests/realworld/run.sh`, `run_doctest.sh`, `run_lua.sh` /
  `run_lua_make.sh` and `run_mruby.sh` into `build/realworld`, at pinned commits (a failed fetch is a SKIP, not a failure).
- The Hexagon checks use clang-19 and `qemu-hexagon-static` from apt, and skip when they are missing.

## Host tools the build assumes

- A C and C++ compiler: gcc and g++. The driver takes the header search path and the GNU version
  from `g++` (`NFCXX_CXX` overrides it), and the current results come from gcc 13.
- `cmake` and `ninja` for EDG and the Path B harness; `make` for QBE and cproc (and for Lua's makefile in
  `tests/realworld/run_lua_make.sh`).
- `ruby` (CRuby, stdlib only): the helper scripts run under it (`scripts/mrb.rb`), or as their native mrbbc builds, which
  need it with the Gemfile's Prism to build (`mruby-scripting.md`, stage 8). The mruby interpreter
  (`scripts/setup-mruby.sh`, with `ninja`) is built only as a test reference; `tests/realworld/run_mruby.sh` runs mruby's
  own rake build (and needs rake).
- `python3` **only in tests**: the oracles of `tests/mruby/run.sh` (the Python originals kept in
  `tests/mruby/oracle/`, including `tests/mruby/qbe-prep.sh`) and the JSON validation of `tests/trace/run.sh`. No build
  step and no `nfcxx`/`nfcc` run uses it.
- `git`, `patch`, `sed`, `flock`, `realpath` and `date` (GNU coreutils) for the setup and wrapper scripts.
- `sccache` is used by CI only. The build works without it.
- Optional, for the Hexagon checks only: `clang-19` and `qemu-hexagon-static` (apt). `tests/hexagon/run.sh` skips
  without a clang that has the Hexagon target.

The C library and the C++ standard library come from the host. Only the compiler stack (EDG, QBE,
cproc) is ours to vendor.

### What still needs which external tool

| Step | External tools beyond gcc/g++ and coreutils | Network |
| --- | --- | --- |
| `scripts/setup-edg.sh` (EDG `cpfe`, `eccp`, `edg_prelink`, `libC.a`) | cmake, ninja, git (submodule `3rd/edg`) | submodule fetch only |
| `scripts/setup-qbe.sh` (QBE and cproc from the fork, and cproc's stage 2 in `build/cproc/stage2`) | make, patch, git (submodules `3rd/qbe`, `3rd/cproc`), libgcc and libstdc++ for the stage-2 link | submodule fetch only |
| `scripts/setup-mruby.sh` (the mruby interpreter, a test reference only) | ruby, ninja, git, flock | one shallow fetch of `mruby/mruby` at the pinned commit |
| `scripts/setup-pathb.sh` (Path B harness `cpfe`, `build/pathb`) | cmake, ninja, git (the `3rd/edg` submodule) | submodule fetch only |
| `scripts/selfhost-cpfe.rb` (cpfe built by nfcxx's qbe backend, `build/selfhost/cpfe`) | ninja (reads the source list from `build/edg`), gcc/g++, after `setup-edg.sh` and `setup-qbe.sh` | none |
| `FRONT_END=build/selfhost/cpfe SELFHOST_OUT=build/selfhost/stage2 scripts/selfhost-cpfe.rb` (stage 2: the nfcxx-built cpfe compiles and links the same sources) | as above | none |

Stage 2 was checked against stage 1: the 22 cases of `tests/run.sh` (qbe) pass with either front end (0 failures); `--emit-c` output matches on 41 inputs after normalising timestamps and temporary names; the object files match on 36 of 37 sources compiled, and the one difference (`tests/cases/qbe_gnu_forms.cpp`) also differs between two runs of stage 1.
| `./nfcxx`, `./nfcc` with the gcc backend | EDG built; gcc | none |
| `./nfcxx`, `./nfcc` with the qbe backend (`scripts/qbe-cc`) | EDG, QBE, cproc built; `tools/qbe-prep` and `tools/weak-symbols` (built on first use with the C++ compiler and ninja); the **mruby interpreter** only on macOS and Linux aarch64 (`strip-atomic.rb`) and for the CIL back end (built on first use by `scripts/mrb.rb`, which then needs ruby and ninja) | none after the setup |
| C-only inputs (`nfcxx x.c`, `nfcc`) | no EDG; the same QBE chain for the qbe backend | none |
| `tests/run.sh`, `tests/lib`, `tests/builtins`, `tests/c`, `tests/eval` | the above | none |
| `tests/trace/run.sh` | python3 | none |
| `tests/pathb/run.sh`, `tests/pathb-ir/run.sh`, `tests/pathb-qbe/run.sh` | the Path B harness, EDG (`libC.a`), QBE, the mruby interpreter (`pathb-qbe-emit.rb`); no python3 | none |
| `tests/mruby/run.sh` | python3 (oracles), the mruby interpreter; optionally the Path B harness, EDG/QBE, clang with Hexagon | none |
| `tests/hexagon/run.sh`, `layout.sh` | EDG, clang-19 with the Hexagon target, qemu-hexagon (run only), the mruby interpreter (`flatlink.rb`) | none |
| `tests/realworld/run.sh`, `run_doctest.sh`, `run_lua.sh`, `run_lua_make.sh` | git; `run_lua_make.sh` also make | fetch of the pinned upstream commit |
| `tests/realworld/run_mruby.sh` | ruby, rake, git | fetch of the pinned mruby commit |

### Which scripts run on mruby

`scripts/mrb.rb script.rb args...` runs a script as its fresh native mrbbc build, else under CRuby (`mruby-scripting.md`,
stage 8; the section name predates it).
The Python scripts they replaced exist only as test oracles.

| Script | Run by |
| --- | --- |
| `scripts/qbe-prep` (`tools/qbe-prep`, C++, built on first use) | `scripts/qbe-cc` (every qbe-backend compile, `nfcxx` and `nfcc`) |
| `scripts/weak-symbols.rb` (`tools/weak-symbols`, C++, built on first use) | `scripts/qbe-cc`, `scripts/gcc-cc` |
| `scripts/pathb-qbe-emit.rb` | `tests/pathb-qbe/run.sh` (Path B IR to QBE IL; `--append-weak`) |
| `tests/hexagon/flatlink.rb` | `tests/hexagon/run.sh` |

Everything else is bash, C or C++. `scripts/mruby-tool-config.rb` is the mruby build configuration, not a helper script.

## Self-hosting plan

1. **Mirror the submodules** (and `mruby/mruby`, fetched by `setup-mruby.sh`). Put copies of the three repositories on an internal git server. Point
   the submodule URLs at it: either change `.gitmodules`, or set `submodule.<name>.url` in the local
   git config. Each pinned commit must exist on the mirror. The pins are the only versions the build
   uses.
2. **Keep the patches valid.** The cproc patches (`cproc-empty-struct`, `cproc-vaarg-aggregate`, `cproc-empty-copy`,
   `cproc-array-qual`) are commits on take-cheeze/cproc branch `nfcxx-asan-combined`, which is the pin; a move of the pin keeps them.
   `setup-edg.sh` edits the EDG base config
   with `sed`, so a new EDG pin needs that edit checked.
3. **Pin the host toolchain.** A container image or an apt list with gcc-13, cmake, ninja, make,
   ruby, rake, patch and git (and python3 where the tests that use it should run). The driver's header discovery depends on the GCC version, so the image
   should not change it silently.
4. **Vendor or mirror the test inputs** (optional for the build): tinyxml2, doctest, Lua and mruby (the last is
   also what `setup-mruby.sh` fetches). All are small. Their licences travel with them.
5. **Optional:** a local package mirror for apt, so Hexagon checks run offline.

## Verified offline

### First check (commit `1fae33e`)

In a fresh clone, with the submodule URLs set to local bare mirrors and the network removed (`unshare -rn`, no proxy
variables, `GIT_ALLOW_PROTOCOL=file`; `curl` to `https://github.com` and to `1.1.1.1` both failed inside it):
`scripts/setup-edg.sh`, `scripts/setup-qbe.sh`, and `NFCXX_BACKEND=qbe|gcc tests/run.sh` (15 of 15 cases each) passed.

### Second check (commit `b75f391` plus this branch's edits): mruby, Path B, no python3 and no ruby

A fresh `git clone` of this branch into a scratch directory, the three submodules and `mruby/mruby` mirrored as bare
repositories, `url.<mirror>.insteadOf` entries for the four GitHub URLs in a `GIT_CONFIG_GLOBAL` file with
`protocol.file.allow=always`, and the whole sequence run inside `unshare -rn` (`curl https://github.com` failed there).
The setup steps ran with ruby, rake and python3 available; the tests ran with `python3`, `ruby`, `rake`, `gem` shadowed
by stubs that exit 127. Results:

| Step | Result |
| --- | --- |
| `scripts/setup-edg.sh` | built (about 4 minutes on a shared 4-core machine) |
| `scripts/setup-qbe.sh` | built |
| `scripts/setup-mruby.sh` | built (about 1 minute); the pinned commit came from the mruby mirror |
| `PATHB_JOBS=4 scripts/setup-pathb.sh` | built (about 4 minutes, cold, no sccache) |
| `tests/run.sh` (qbe, gcc), `tests/lib/run.sh`, `tests/builtins/run.sh`, `tests/c/run.sh` (22 passed), `tests/c/cc-mode.sh` (145 passed), `tests/eval/run.sh` | pass without python3, ruby and rake |
| `tests/pathb/run.sh`, `tests/pathb-ir/run.sh` (1997 node occurrences, 0 unsupported) | pass without python3, ruby and rake |
| `tests/pathb-qbe/run.sh` | 74 programs, 74 built, 74 ran, 58 match EXPECT, 16 trapped as required, 0 refused, 0 failed, without python3, ruby and rake. The first run failed all 74 on a relative `PATHB_CPFE` that `scripts/pathb-dump` could not use from its working directory; fixed in the script on this branch. |
| `tests/mruby/run.sh` (python3 back on the path) | 32 passed; the qbe-prep corpora compared 145 inputs identical; the tinyxml2, doctest and Lua corpora skipped (not cached) |

So the build and the qbe-backend compile chain need python3 for nothing, and ruby and ninja only for `setup-mruby.sh`.
That is what the host-tool list above claimed at the time; since stage 8 of `mruby-scripting.md` the scripts run under CRuby
and `setup-mruby.sh` builds only a test reference.

Not exercised in either check: `tests/trace/run.sh` (python3, no network use, but it was not run here), the Hexagon
checks (clang-19 with the Hexagon target and qemu-hexagon are apt packages), and `tests/realworld/*` (the sources
come from GitHub; mirrors of tinyxml2, doctest, Lua and mruby would be needed; the mruby *interpreter* build of
`setup-mruby.sh` is covered above, but `run_mruby.sh`'s own rake build was not run).

Notes from the checks:

- A mirror is a plain `git clone --bare` of each submodule's gitdir. `git submodule update --depth 1`
  fetches by SHA and worked against these bare mirrors, including the shallow EDG one, so no
  `uploadpack.allowAnySHA1InWant` setting was needed.
- The `file://` protocol must be allowed: `git -c protocol.file.allow=always`, or `GIT_ALLOW_PROTOCOL=file`
  in the environment. The environment variable was enough for `setup-qbe.sh`.
- `setup-qbe.sh` runs `git submodule update --init 3rd/qbe 3rd/cproc` every time. `setup-edg.sh` and
  `setup-pathb.sh` only update `3rd/edg` when it is missing.
- `setup-mruby.sh` fetches `https://github.com/mruby/mruby` by SHA into `build/mruby-tool/src`; a
  `url.<mirror>.insteadOf` entry redirects it (the URL is not a submodule, so `.gitmodules` does not cover it).
- Disk: a full build tree (EDG, QBE, mruby, Path B) takes about 4.3 GB; the four mirrors 113 MB.
- Nothing else in the build or in `tests/run.sh` reaches the network or files outside the clone, apart
  from the host toolchain listed above.

## Float-to-integer in the stage-2 front end

The stage-2 front end (`scripts/selfhost-cpfe.rb` with `FRONT_END` set to the stage-1 `cpfe`) aborted on an out-of-range
`__float128` or `long double` to integer conversion. EDG folds such a constant in its own code, and that code calls the
checked runtime helper (`__nfcxx_f128_to_s` in `be/nfcxx_ldrt.c`). Stage 1 is built by gcc, so it gave the x86-64 result.

The stage-2 link now uses the x86-64 variant of the runtime (`NFCXX_LDRT_X86=1 scripts/pathb-ldrt.rb`, compiled with
`-DNFCXX_FLOAT_TO_INT_X86`). It saturates like gcc on x86-64 (a `__float128` value above the maximum gives the maximum,
below the minimum the minimum, NaN the maximum), and a `long double` value that does not fit gives the x87 integer
indefinite. User programs still link the default archive, which traps. `tests/float-to-int/run.sh` checks both.

## `__int128` on the qbe path

cproc (the qbe backend's C front end) has `__int128` and `unsigned __int128` as soft 128-bit integers (PROPSOFT, like
`long double`): each operation and conversion is a call of a helper of be/nfcxx_ldrt.c (`__nfcxx_i128_<op>`), so a value is
a 16-byte object. Not handled yet: bit-fields, `switch` and pointer arithmetic on `__int128`. `tests/int128/run.sh` compares
the programs with gcc's output.

The qbe path still has two gaps for `tests/pathb-qbe/cases/float128_ops.cpp`: the float classification built-ins
(`__builtin_isnormal`, `isinf`, `signbit`, ...) are not in cproc, and a `long double` passed to a variadic function is
passed in two integer registers, not on the stack (SysV passes it in memory), so `printf` reads the wrong value.
