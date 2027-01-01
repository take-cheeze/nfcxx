# nfcxx as the C++ compiler of a build system

`nfcxx` compiles one command line at a time, for a build system that runs it as `CXX` (CMake, ninja, mruby's rake
build). Before this note its option loop passed every option it did not know to `eccp`, which rejected them, so a
CMake compile line failed on its first translation unit. `tests/cxx-driver/run.sh` (CI: `ci.yml`) covers the options
below, on the gcc backend.

## Options

| Option | Handling |
| --- | --- |
| `-std=gnu++NN` | `-std=c++NN` with GNU's extensions, on both back ends: `__STRICT_ANSI__` is not defined, `1.0i` is a number, and libstdc++ treats `__int128` as an integer type (EDG's `--no_strict_gnu`). `-std=c++NN`, and no `-std` at all (`c++23`), are strict. A C source is `gnu17`, as with gcc. Test: `tests/cxx-driver/run.sh` |
| `-W*`, `-w` | dropped: warnings do not change the object code (no `-Werror`) |
| `-pipe` | dropped: the stages talk through pipes instead of temporary files; the output is the same (ninja's `configure.py` passes it) |
| `-Wl,*` | passed to the host link as an EDG `--c_to_obj_option` (order-independent options such as `-Wl,-rpath,DIR`, `-Wl,-E`, `-Wl,--gc-sections`). eccp puts its `--c_to_obj_option` items before every object and archive, so the order-dependent options cannot stay where they are. `--no-as-needed` (alone or as `-Wl,--no-as-needed,LIB,...`, find_package(Torch)'s form) becomes one `--no-as-needed` for the whole link, its items stay inputs in place, and the `-Wl,--as-needed` that closes such a span is dropped: every library is then kept in DT_NEEDED, which only adds entries; `-Wl,--as-needed` alone applies to the whole link. The others (`--whole-archive`/`--no-whole-archive`, `--start-group`/`--end-group`, `-Bstatic`/`-Bdynamic`, `-Wl,--as-needed,...`) are refused with exit 2 for C++ inputs. A file the link writes (`--dependency-file=`, CMake 4's relative `CMakeFiles/T.dir/link.d`; `-Map=`) is made absolute when its directory exists, since eccp links in a temporary directory. Before this change every `-Wl,*` was rejected by eccp ("unknown option"). Test: `tests/cxx-driver/run.sh` |
| `-fexceptions`, `-fwrapv`, `-fno-strict-aliasing` | accepted: EDG always lowers exceptions; the C side already gets the other two |
| `-fvisibility=*`, `-fvisibility-inlines-hidden` | ignored, as `nfcc` ignores them (`docs/notes/realworld.md`). They change the exports of a `-shared` object; that is the one place this could matter |
| `-fPIC`, `-fPIE`, `-pie`, `-rdynamic` | passed to the C compile and the link |
| `-pthread` | passed to the C compile and the link; defines `_REENTRANT` |
| `--version`, `-dumpmachine`, `-dumpversion`, `-print-*`, a lone `-v`, `-Wl,--version` without an input | `scripts/nfcxx-query.rb`: the host compiler's answer, except for `--version`. Meson takes a compiler for GCC when that says "Free Software Foundation", so the line about the host compiler has the words |
| `-x c++-header`, `-x c-header` (CMake's `target_precompile_headers`) | `scripts/nfcxx-pch.rb`: on Path B (`docs/notes/pathb-edg-pch.md`), emits a real EDG precompiled header at `X.gch` (`--create_pch`) and subsequent `-include X` compiles auto-load it (`--use_pch`). Without Path B's fixed-address mmap `cpfe` (or under `NFCXX_NO_PCH=1`), compiles the header as a source for its errors and dependency file and writes a line of text at `X.gch`; without any Path B `cpfe` an empty source includes the header, as `eccp` takes no file named `X.hxx`. Tests: `tests/cxx-driver/run.sh`, `tests/pathb-pch/run.sh` |
| `-static`, `-static-pie`, `-static-libgcc`, `-static-libstdc++` | eccp knows none of them, so they are passed to the C compiler that links (`-static` also to the compile). The links of both back ends name `-lstdc++` and `-lgcc_s`, so the C compiler's own handling is not enough: a `-L` of a directory that holds only the static form comes first. gcc back end (`scripts/static-libs.rb`): a `libgcc_s.a` script for `libgcc_eh`, and a copy of `libstdc++.a` with the symbols EDG's runtime and the EH shim also define made weak, so theirs take precedence as in a dynamic link and the program's own duplicate definitions stay an error. Path B (`scripts/pathb-static.rb`, `scripts/pathb-ldrt.rb`): scripts for `libgcc_eh` and the system's `libstdc++.a`. Test: `tests/cxx-driver/run.sh` (Linux) |
| `-no-pie`, `-shared-libgcc`, `-nostartfiles`, `-nodefaultlibs`, `-nostdlib`, `-nolibc` | passed to the link, dropped for a `-c`. The driver's own link still names libstdc++, libgcc_s, libpthread and libm under `-nostdlib` and `-nodefaultlibs`; only what the C compiler adds itself (the C library, the startup files) goes away. Test: `tests/cxx-driver/run.sh` (Linux) |
| `-isystem DIR`, `-isystemDIR` | a system include directory, after the host's own |
| `-iquote DIR`, `-iquoteDIR` | searched as `-IDIR`, so also for `<...>` includes (gcc searches it for `"..."` only). Before, DIR was taken as an input file ("is a directory"). Test: `tests/cxx-driver/run.sh` |
| `-idirafter DIR`, `-idirafterDIR` | as `-isystem DIR`: after the `-I` directories. Before, DIR was taken as an input file. Test: `tests/cxx-driver/run.sh` |
| `-ffunction-sections`, `-fdata-sections` | passed to the C compile (`--c_to_obj_option`), for CMake builds that link with `-Wl,--gc-sections`; eccp rejected them ("unknown option"). Test: `tests/cxx-driver/run.sh` |
| `-mISA` (`-mavx2`, `-mlzcnt`, `-march=...`) | the macros gcc predefines with them (`__AVX2__`, `__LZCNT__`, ...: `scripts/nfcxx-isa-macros.rb`) are `-D` options of the front end on both backends, and the options are passed to the C compile of the gcc backend, so an intrinsic of that ISA expands. Before, the driver collected them and dropped them (no macros, no ISA). Test: `tests/cxx-driver/run.sh` |
| `__attribute__((target("...")))`, `#pragma GCC target` | every x86 name GCC accepts (`lzcnt`, `avx512bw`, `gfni`, `no-avx`, `arch=...`) is accepted (EDG knew the multiversioning names up to `avx512f`); the gcc backend writes the attribute into the generated C and EDG does not inline such a function into a caller without it, so its intrinsics expand. Path B expands `_lzcnt_*` and `_tzcnt_*` itself; another `__builtin_ia32_*` is refused (the default backend then builds the unit with gcc). The functions under `#pragma GCC target` are not function versions (GCC's rule), so Highway's member operators under its pragma are accepted (EDG's multiversioning refused a `target` special member function). Tests: `tests/cxx-driver/run.sh`, `tests/cases/x86_target_lzcnt_tzcnt.cpp`, `tests/cases/x86_pragma_target_operators.cpp` |
| `-I DIR`, `-D NAME`, `-U NAME` (separate argument, as mrustc's Makefile writes them) | joined to `-IDIR` etc. The joined form was the only one the host dependency pass (`-MMD`) saw, so with the separate form it ran without the include path and failed ("No such file"). Test: `tests/cxx-driver/run.sh` |
| `-lNAME` | `--c_to_obj_lib=NAME`: the host linker resolves it. eccp's own search (`-l` in its prelinker) looks only in `-L` directories and `/lib`, `/usr/lib`, which misses a multiarch `libm` |
| `-E` (with `-P`, `-o`, `-x c++`, and `-` for a source on stdin) | the host C++ compiler preprocesses, as `nfcc` does for C; mruby's presym step and CMake's GLES3 header probe run the compiler this way |
| `-include FILE` | EDG's `--preinclude`: the header is found through the include paths and its macros are visible (Effekseer's `-include EGL/egl.h`) |
| `-c` with `-MD`/`-MMD` and `-MF`/`-MT`/`-MQ`/`-MP` | the host preprocessor writes the dependency file (`-M`/`-MM`), as `nfcc` does; a dependency option without `-c` is refused |

### Flags and environment variables

Options are flags; the environment variables are the fallback (a build system or script that cannot change a command line sets one
once), and the flag wins when both are given. Tool and host locations stay variables, as `CC=` does.

| Flag | Variable (fallback) | What it does |
| --- | --- | --- |
| `--backend=pathb\|qbe\|gcc` | `NFCXX_BACKEND`; `NFCXX_PATH=b` is `--backend=pathb` | the backend; `--backend=pathb` is Path B by name (no fallback to gcc) |
| `--ir-opt=LIST` | `NFCXX_IR_OPT` | the Path B IR passes (`docs/notes/pathb-ir-passes.md`); `--ir-opt=off` turns the .cu device passes off |
| `--eh-unwind`, `--no-eh-unwind` | `NFCXX_EH_UNWIND=1` | cleanups of unwound frames run in the system unwinder (gcc and qbe backends) |
| `--no-eh-shim` | `NFCXX_EHSHIM=0` | link without the EH shim |
| `--patch-state=DIR` | `NFCXX_PATCH_STATE` | experimental: unoptimized `-c` objects, only changed functions recompiled (`docs/notes/pathb-function-patch.md`) |
| `--instantiate=used\|auto` | `NFCXX_INSTANTIATE` | where templates are instantiated |
| `--cache=DIR`, `--cache-log=FILE` | `NFCXX_CACHE`, `NFCXX_CACHE_LOG` | the compile cache, below |
| `--keep-intermediates` | `NFCXX_KEEP_INTERMEDIATES=1` | keep the temporary directory of a compile and link |
| `--trace=FILE`, `--time-log=FILE` | `NFCXX_TRACE`, `NFCXX_TIME_LOG` | `docs/notes/tracing.md` |
| `-fuse-ld=NAME` | `NFCXX_LD=NAME` | the linker (`ld.NAME` on PATH), `nfld`, this repository's, or `system`, the host compiler's own. Default: nfld's native build (`docs/notes/nfld.md`, "The default linker") |
| `--promote-slots=on\|off`, `--unroll=on\|off`, `--struct-slots=on\|off` | `NFCXX_PROMOTE_SLOTS`, `NFCXX_UNROLL`, `NFCXX_STRUCT_SLOTS` (0 or 1) | optimizations of .cu device code (`docs/notes/gpu.md`) |
| | `NFCXX_SM`, `NFCXX_SM_DETECT` (0 or 1) | the SM of .cu device code (`120a`, `86`); unset, the machine's GPU's from `nvidia-smi` (75 without a GPU, or with `NFCXX_SM_DETECT=0`) (`docs/notes/gpu.md`) |
| | `NFCXX_CUDA_FMAD`, `NFCXX_CUDA_FAST_MATH`, `NFCXX_CUDA_CHECKS`, `NFCXX_CUDA_CHECK_MERGE`, `NFCXX_CUDA_CHECK_PROVE`, `NFCXX_CUDA_NSW`, `NFCXX_CUDA_OCCUPANCY` (0 or 1) | float contraction (default on), nvcc's `-use_fast_math` (default off), device null and bounds checks (default on), one trap per run of checked loads (default on), the removal of checks a range analysis proves (default on) signed arithmetic that does not overflow, as C++ and nvcc assume (default on; 0: it wraps, as host code's) and a register cap for a kernel with `__launch_bounds__` one allocation step over an occupancy step, kept when nothing spills (default on; `scripts/ptxas-occupancy.rb`) of .cu device code (`docs/notes/gpu.md`) |
| `--pathb-c=gcc` | `NFCXX_PATHB_C=gcc` | with Path B, the .c inputs go through `gcc-cc` |
| `--dialect=`, `--obfuscate-kernels`, `--cuda-driver=`, `--module-dir=` | `NFCXX_DIALECT`, `NFCXX_OBFUSCATE_KERNELS`, `NFCXX_CUDA_DRIVER` | as before |

Stay variables: `NFCXX_GCC`, `NFCXX_CC`, `NFCXX_CXX`, `NFCXX_COSMOCC`, `NFCXX_SYSTEM_PATHS`, `NFCXX_SYS_INCLUDES`, `NFCXX_K1OM_ROOT`,
`NFCXX_MACOS_SYSROOT`, the CUDA tuning (`NFCXX_SM`, `NFCXX_CUDA_*`, `NFCXX_INLINE_DEVICE`, ...) and the SYCL build's (`NFCXX_SYCL_*`).
Between our own scripts the settings are flags too: `scripts/pathb-cc` (`--asan`, `--safe-pointers`, `--sanitize=`, `--ir-opt=`,
`--emitter=`, `--keep=`), `scripts/pathb-dump` (`--ir-loc`, `--ir-scopes`, `--borrow`, `--sanitize=`, `--overflow=`, `--cuda-device`),
`scripts/pathb-ssa-build` (`--qbe=PATH`) and `scripts/qbe-cc` (`--c-input`, `--eh-unwind`, `-fsanitize=address`). The front end (`be/nfcxx_ir.c`)
itself reads `NFCXX_IR_LOC`, `NFCXX_IR_SCOPES`, `NFCXX_IR_SANITIZE`, `NFCXX_PATHB_BORROW` and `NFCXX_PATHB_MODE` from its environment; `pathb-dump` sets
them from its flags, so only that one script exports them.

### Compile cache (`--cache=DIR`)

Opt-in: with `--cache=DIR` (or `NFCXX_CACHE=DIR`; the flag wins), a `-c` compile of one C++ source with `-o OBJ` is kept under `DIR/objects/<key>`, and an identical
compile later copies the object back with its `<stem>.ti` and `<stem>.ii` (the link reads those records beside the object). The key
covers the command as given, the absolute output path (the prelinker records it in the `.ti`), the working directory, the source
and each header the host preprocessor lists (hashed), every `NFCXX_*` variable, the driver and `scripts/` (and `tools/weak-symbols`, `tools/qbe-prep`), the EDG and QBE binaries,
and the host compilers' versions.
The host preprocessor is not the front end (`__EDG__`, flags such as `-funsigned-char`, `__has_include`), so EDG also
preprocesses the source with the compile's own command (`pathb-cc --fe-preprocess`, or `eccp -E`): the key takes that
output (which also expands `__TIME__`) and every file its line markers name. A unit whose asm has `.incbin` or
`.include` is not cached. It runs while the lookup hashes the toolchain, so on a multi-core machine it adds no measurable time.
Not cached: `.cu` (its device image is, below) and C inputs, `-E`, `-MD`, several sources in one command, and an `-o` without
an extension. A header whose path has a space is not tracked, so its change would not invalidate the key. Test 15 of
`tests/cxx-driver/run.sh` covers a hit that links, and a changed header.
The same cache serves the Path B route (the default on x86-64 Linux, `scripts/pathb-cc`): a Path B key adds `backend: pathb` and
the Path B front end (`PATHB_CPFE`, the files of `PATHB_BASE`), so a Path B object and a gcc-route object never share an entry,
and a Path B entry holds the object only. `tests/nfcxx-cache/run.sh` covers both routes.

A `.cu` compile is not kept as an object, but its device image is: under `DIR/cu-device/<key>`, the device IR and the
PTX modules with their cubins. The key covers the device unit the rewriter writes and its kernel list, the `-D`/`-U`
options and the toolkit version macros, the SM, `NFCXX_CUDA_JIT` and the module budgets, the device front end
(`cpfe`, `scripts/pathb-dump`, its base directory), `pathb-ptx-emit` and the ptxas version. A hit skips the device
front end, the emitter and ptxas; the rewriter, the embed step and the host compile still run. On ggml-cuda (RTX 2060
machine) mmvq.cu went from 249 s to 23 s (ptxas was 222 s of it), while binbcast.cu is almost all host compile: two of about
350 s each (the second pass, for its kernel instances, runs with the cache off), and about 8 s of device stages. `--cache-log` logs these lookups as `== F.cu device unit`. `tests/cuda/run.sh`
covers a miss, a hit whose program runs, and a changed kernel.

With `--cache-log=FILE` (or `NFCXX_CACHE_LOG=FILE`) as well, each lookup appends its key inputs (the bytes that are hashed, one block per compile headed by `== OUT (SRC)`), then `key KEY`, then `hit` or `miss`. Diff the input blocks of a miss against the last hit for the same output to see which input changed. The cache and log options (and `--time-log`, `--trace`) are left out of the key, so logging never causes a miss.

#### Checking the caches against a clean build

`scripts/objcheck.rb A.o B.o` compares two x86-64 ELF objects function by function (Clangwerk's `bench/objcheck.cpp`
and `objsame.py`): placement, label names and relocation form are tolerated; instructions, references (anonymous data by
its bytes), data, symbol attributes, `.init_array` and the unwind tables are not. `scripts/objcheck-edits.rb` makes
scripted random edits of a program and compares, after each, this cache (both back ends), the Path B function and object
caches and a precompiled header with the clean build. `tests/objcheck/run.sh` runs both (CI: the driver suites leg).

The object cache's output differs from the whole-module build in alignment NOPs inside functions (a split function
starts its own object, so its `.p2align 6` loops get other padding). `--padding` tolerates that and nothing else, and
`objcheck-edits.rb` counts the comparisons that needed it.

Known stale hits of this cache (asserted by the test): the key hashes the headers that `$NFCXX_CXX -M` lists, which are
not all the front end reads. A header included only under `__EDG__`, `_OPENMP` (`-fopenmp`) or `__CHAR_UNSIGNED__`
(`-funsigned-char`), a `__has_include` of a header that appears, a file named by `.incbin`, and `__TIME__` without
`SOURCE_DATE_EPOCH`.

#### Remote tier: the GitHub Actions cache (`NFCXX_CACHE_REMOTE=gha`)

`NFCXX_CACHE_REMOTE=gha` keeps the same objects in the GitHub Actions cache, one entry per key, the way sccache's GHA
backend does (not as one directory saved by `actions/cache`). A local miss is looked up remotely and a hit is copied to
`DIR/objects/<key>`; a new local entry is stored remotely after it is written. `NFCXX_CACHE` is still the local side
(without it, a temporary directory is used). The entry is a tar of `obj`, `ti` and `ii`, under the key `nfcxx-<key>`
with the version the SHA-256 of `nfcxx-cache-v1` (a change to that namespace drops every entry).
`scripts/nfcxx-cache-gha.rb` (standard library only) makes the calls: CreateCacheEntry, PATCH to the signed upload URL
with `Content-Range`, FinalizeCacheEntryUpload, GetCacheEntryDownloadURL and GET. It needs `ACTIONS_RESULTS_URL`,
`ACTIONS_RUNTIME_TOKEN` and `ACTIONS_CACHE_SERVICE_V2` set, which a workflow step has when it runs with the cache
enabled. A remote failure is a miss, or a store that did not happen, with a note on stderr: a build does not fail for its
cache. `NFCXX_CACHE_REMOTE` is left out of the key, and the CUDA second pass runs with it off.

Scope: only the object cache. A `.cu` device image (`DIR/cu-device`) stays local. The protocol is checked against a mock
of the service in `tests/gha-cache/run.sh` (the requests, the answers, immutability, path safety, and the driver's two
functions taken from `nfcxx`). The live service is not reachable from the development sandbox, so the first run in a
workflow is the test of the real one. The GitHub Actions cache is 10 GB per repository and is shared with sccache and
`actions/cache`; the workflows do not set `NFCXX_CACHE_REMOTE` yet.

### Options that change the language, the layout or the checks

`scripts/pathb-options.rb` holds them. In each group the last option wins, and an opposite form undoes it.

| option | back ends | what happens |
| --- | --- | --- |
| `-fno-rtti`, `-fno-exceptions` | both | EDG's `--no_rtti`, `--no_exceptions`: `typeid` or `throw` is an error and the macros (`__GXX_RTTI`, `__cpp_rtti`; `__EXCEPTIONS`, `__cpp_exceptions`) are undefined. Without RTTI exceptions still work |
| `-fshort-enums`, `-fpack-struct[=N]`, `-funsigned-bitfields`, `-fno-char8_t` | both | EDG's switches; the sizes, offsets and values are g++'s (a `.c` input gets the first three too; where the system C compiler is clang, the gcc back end's C files keep signed bit-fields, with clang's warning). As with GCC, a program built so does not share affected types with libraries built without them |
| `-fsigned-char`, `-funsigned-char` | Path B | plain `char` is signed or unsigned, at run time, in constants and in `<climits>`. Without one it is the ABI's: unsigned on arm64 Linux, signed on x86-64 and macOS |
| `-ftrapv` | Path B | signed `+ - *` and unary `-` abort on overflow (the checks of `-fsanitize=signed-integer-overflow`, without the report) |
| `-ftrivial-auto-var-init=zero`, `=pattern` | Path B | a local without an initializer starts as zero bytes, or as `0xFE` bytes (padding too; a `bool` is false) unless it is `__attribute__((uninitialized))` |
| `-fstack-protector`, `-strong`, `-all` | Path B, x86-64 and arm64 Linux | a guard word above the locals (`%fs:40`; on arm64 `__stack_chk_guard`), checked before the function returns; a changed one calls `__stack_chk_fail`. The first two guard every function that keeps a local in memory; `-all` guards all. The frame is ordered as GCC's, from the bottom: spilled registers, scalars, structs and unions, arrays, character arrays, the guard. So an array's overflow reaches the guard before a pointer; an array inside a struct can still change the members after it and the locals above. QBE's `-G` (`scripts/qbe-amd64.patch`) |

### Options Path B does not know

The gcc back end refuses every option that is not in the table (eccp says `unknown option`). Path B sorts them
(`scripts/pathb-options.rb`):

- An option that changes the layout of data or what the program does (`-fnon-call-exceptions`,
  `-fshort-double`, `-fabi-version=`, ...) is refused with status 2.
- A hint for GCC's optimizer or its messages (`-fno-plt`, `-ffast-math`, `-fdiagnostics-color=`, ...) is accepted silently.
- Any other `-f` or `--` option gets `nfcxx: warning: unknown option NAME ignored`. CMake's `check_cxx_compiler_flag` reads that
  message as "not supported", so a project leaves the option out. On a host other than x86-64 or arm64 Linux, `-fopenmp` (the
  pragmas have no effect there) and the stack protector's options get a warning too.
- `-fopenmp` compiles the pragmas on x86-64 and arm64 Linux: `docs/notes/pathb-openmp.md`.

## The rpg-maker-clone desktop target, built with nfcxx as CXX (2026-10-10)

Recipe (`CMakeLists.txt` at the repo root; `build_config.rb` for mruby): `cmake -G Ninja`, SDL2 and SDL2_mixer dev
packages, EGL/GLES headers (Effekseer's GL backend), `ruby` with `rake` and `gperf`, the submodules at their pins
(`3rd/mruby`, `lvgl`, `quickjs`, `uni-algo`, `effekseer`, `ng-log`, `gflags`, `stb`, `inicpp`, `mruby-*`), and the
two Unicode tables `$cp932_table` and `$jis0208_table` (`scripts/native-build-without-nix.bash`, hashes checked).
`CC=nfcc` for C, `CXX=nfcxx` for C++, `NFCXX_BACKEND=gcc`. The reference build with gcc 13 completes.

The first failures, with the driver as it was before this change, were: every C++ translation unit failed on an option
of the table above (`-pthread`, `-MD`, `-isystem`, `-std=gnu++17`, `-E`, `-fPIE`), and the mruby host build failed on
`-E`. After the driver change:

| Cause | Where | Example | Class | Status |
| --- | --- | --- | --- | --- |
| Driver options (table above) | every C++ TU | `eccp: unknown option: -pthread` | bug (driver interface, undocumented) | fixed on `claude/cxx-driver-build-flags` |
| `-lm` on the link | mruby `mrbc` | `library "m" does not exist` | bug | fixed (same branch) |
| `-include EGL/egl.h` read as a second source | Effekseer `EffekseerRendererGL.*.cpp` (12 TUs) | `eccp: cannot compile additional non-modules files` | bug (driver) | fixed (same branch) |
| CMake's GLES3 probe, `CXX -E -x c++ -` with the source on stdin, failed; GLES3 looked absent and Effekseer was left out | `CMakeLists.txt` (the probe), so the link lacked `libEffekseer` (undefined `Effekseer::` symbols) | `undefined reference to 'Effekseer::Matrix44::Matrix44()'` | bug (driver) | fixed (same branch) |
| CMake `POSITION_INDEPENDENT_CODE` probes fail (`-fPIE`, `-pie`), so ng-log's `config.h` has `HAVE_PREAD`, `HAVE_MODE_T` unset and its sources fail (`mode_t` redeclared, `pread` linkage) | `3rd/ng-log/src/logging.cc:100,131` | `invalid redeclaration of type name "mode_t"` | bug, consequence of the driver | fixed (same branch); the probes must be rerun (`cmake -U HAVE_PREAD ...`) |
| `-fvisibility=hidden` on ng-log | 9 ng-log TUs | `eccp: unknown option: -fvisibility=hidden` | new gap (inconsistent with `nfcc`) | fixed (ignored; see table) |
| gcc 13's `immintrin.h` pulls `amxtileintrin.h`, which needs `__builtin_ia32_ldtilecfg`, which EDG does not know | `src/main.cxx`, `sdl_input.cxx`, `sdl_audio.cxx`, `voicevox_tts.cxx`, via `SDL_cpuinfo.h:111` | `/usr/lib/gcc/x86_64-linux-gnu/13/include/amxtileintrin.h:42: identifier "__builtin_ia32_ldtilecfg" is undefined` | new gap (x86 target builtins) | open. Workaround `-DSDL_DISABLE_IMMINTRIN_H` (the four TUs compile; checked) |
| GNU computed goto (`goto *optable[insn]`) with a `const void *` table; EDG requires `void *` | mruby `src/vm.c:1773` via `mrbc/src/vm-cxx.cxx`, 100+ errors | `in "goto *expr", expr must have type "void *"` | new gap; `realworld.md` covers the C path only | open. Workaround `MRB_USE_VM_SWITCH_DISPATCH` (the mruby host library and `mrbc` then build; checked) |

| Effekseer (C++ in `3rd/effekseer`, enabled once the GLES3 probe passes) | `3rd/effekseer/.../Effekseer.Manager.cpp` | `Internal error: assertion failed: dump_initializer_part: can't generate code for partial aggregate` (`3rd/edg/src/c_gen_be.c:8096`) | new gap (EDG's C back end cannot emit a partly initialised static aggregate). Not isolated to a line; this is the last failing TU, so `rpg_maker_clone` does not link | open |

Checked with the flags `build.ninja` records (`nfcxx` in place of `c++`): the four SDL-including `src/` TUs (with the
workaround), `src/log_*`, `window_title`, `error_dump`, the nine ng-log sources, the other Effekseer and
EffekseerRendererGL sources, and the 24 C++ sources of `mruby-rgss`, `mruby-mvjs`, `mruby-lcf`, `mruby-rpg2k` and
`mruby-wolf` (compiled with `src/main.cxx`'s flags plus the gems' include paths; the rake build was not used for
these). At the end of the session the nfcxx build of the desktop target had one failing step left (Effekseer.Manager),
so the executable was not linked. Not checked: the link and a run of `rpg_maker_clone`; the qbe backend (its
submodules were not initialised).

`CMAKE_CXX_STANDARD` is not set by the project, so `nfcxx` compiles it as `c++23` where `g++` would use `gnu++17`.
That is not a failure, but it is a difference to keep in mind.
