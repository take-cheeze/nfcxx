# nfcxx

Experimental C++ compiler built on the EDG front end (Apache 2.0). See `docs/DESIGN.md`; `docs/README.md`
indexes the notes and gives the current status and known limitations, test by test.

```
git submodule update --init --depth 1   # fetch 3rd/edg
scripts/setup-edg.sh      # build EDG (3rd/edg submodule) into build/edg (~3 min)
scripts/setup-qbe.sh      # build QBE (3rd/qbe) into build/ (the code generator of Path B)
                          # ... then scripts/setup-mrbbc-scripts.sh: the driver's compiled helpers, when bundler's gems and libuv-dev are there (docs/notes/mrbbc-pathb.md)
                          # the helper scripts run under CRuby (scripts/mrb.rb), or as their native mrbbc builds when fresh
scripts/setup-cppfront.sh # cppfront v0.8.2 (Cpp2 to C++1) into build/, for .cpp2 inputs (experimental; docs/notes/cpp2.md)
./nfcxx hello.cpp2 -o hello  # Cpp2: cppfront translates it, then the C++ pipeline above (experimental)
tests/cpp2/run.sh         # Cpp2 inputs: build, -c and link, mixed with .cpp, includes, a syntax error (experimental)
scripts/setup-microhs.sh  # MicroHs v0.17.8.0 (Haskell to C) and containers/mtl into build/, for .hs inputs (experimental; docs/notes/haskell.md)
./nfcc Main.hs -o prog    # Haskell: MicroHs translates the program to C, then nfcc compiles it with MicroHs's runtime (experimental)
tests/hs/run.sh           # Haskell inputs: modules, the FFI, packages, nfcxx with C++, -c then link, .lhs (both backends)
scripts/setup-antt.sh     # AnTT (proof assistant, cubical type theory; anthropics/rattle antt/) into build/antt, ~15 min (docs/notes/antt.md)
tests/antt/run.sh         # the AnTT proofs in antt/: antt check, the slow kernel antt-core, a wrong proof refused (skips without antt)
./nfcxx hello.cpp -o hello   # default on x86-64 Linux: C++ -> EDG IL -> Path B IR -> QBE -> asm (docs/notes/pathb-default.md)
./nfcxx --backend=gcc ...    # C++ -> C -> gcc -O2 -fwrapv -fno-strict-aliasing (the default where Path B is not built)
./nfcxx --emit-c hello.cpp   # print the generated C
./nfcxx x.cpp -o x           # loop vectorizer of the QBE back end, on by default on amd64 Linux (SSE2; 3rd/qbe/doc/vectorize.md)
./nfcxx -fno-tree-vectorize x.cpp -o x # the same without the vectorizer
./nfcxx -fassociative-math x.cpp -o x # also vectorize float sums: they are reassociated, so the last bits can change (tests/vectorize/assoc/run.sh)
./nfcxx -fsanitize=address x.cpp -o x # AddressSanitizer via the gcc backend (docs/notes/asan.md); tests/asan/run.sh
./nfcxx -fsafe-pointers x.cpp -o x # Fil-C-style pointer checks on Path B, prototype (docs/notes/safe-pointers.md); tests/safeptr/run.sh
./nfcxx -fborrowck x.cpp -o x # local borrow checker before each Path B compile: lifetime errors fail the build (-fborrowck=warn: are warnings; docs/notes/pathb-borrowck.md, "Driver"); tests/borrowck/run.sh
./nfcxx --trace=t.json x.cpp # Chrome/Perfetto trace of the driver steps (docs/notes/tracing.md)
build/nfcgrind/nfcgrind --collect-from=main --annotate ./x # callgrind-style Ir per function and source line from -g debug info, no valgrind (tools/prof/nfcgrind.c, docs/notes/nfcgrind.md)
tests/nfcgrind/run.sh     # nfcgrind against callgrind, gcc and Path B -g builds
./nfcxx --profile-ir x.cpp -o x; NFCXX_PROFILE_IR=x.cg ./x # block counters: callgrind-style Ir per line at native speed, switched at start-up (docs/notes/profile-ir.md)
tests/profile-ir/run.sh   # --profile-ir against nfcgrind and callgrind, every counter mode, exceptions, -c
./nfcc -c x.c -o x.o         # drop-in cc for C, for make/rake/autoconf (docs/notes/realworld.md)
tests/run.sh              # regression cases in tests/cases (// EXPECT: <exit code>); C++17 evaluation order: docs/notes/eval-order.md
./nfcxx x.cpp # GNU extended inline asm (__asm__) on the qbe backend: lowered to out-of-line thunks, x86_64 (docs/notes/inline-asm.md); tests/c/inline_asm_*.c
./nfcxx --freestanding x.cpp # headers from lib/ only, no hosted libc++/libstdc++ (docs/notes/freestanding.md)
tests/lib/run.sh          # freestanding library tests (both backends)
tests/builtins/run.sh     # compiler builtin probes (docs/notes/builtins.md)
./nfcxx -shared x.cpp -o x.so # shared object; lib/eval/ evaluates C++ snippets at run time (docs/notes/eval.md)
tests/eval/run.sh         # nfceval library and -shared (both backends; Path B also in process through qbemir, NFCEVAL_JIT=qbemir)
tests/backtrace/run.sh    # fast call stack capture by frame pointers, lib/backtrace (docs/notes/fast-backtrace.md)
tests/ffi/run.sh          # nfcffi (lib/ffi): C compiled at run time, called through C++ function types (docs/notes/ffi.md)
./nfcxx --bundle-libs x.cpp -o x # copy libstdc++, libgcc_s and the program's own .so files into x (also -shared, nfcc; docs/notes/bundle.md)
./nfcxx nix develop       # a user-space Nix for flakes: build, run, shell, develop, flake ... without root, daemon or /nix (docs/notes/nix.md)
tests/nix/run.sh          # nfcxx nix: language, store paths, sandboxed builds, flakes; compared with stock nix when it is there
tests/bundle/run.sh       # nfcbundle: bundled executables and shared objects run without their libraries (both backends)
LIBTORCH=dir tests/bundle/torch.sh # libtorch with CUDA bundled into one 2.4 GB program, plugins through --bundle-stubs (by hand)
./nfcc app.c -lcuda -o app   # -lcuda (or CMake's CUDA::cuda_driver) goes through libcudart: no libcuda.so.1 to link or start (docs/notes/cuda-driver.md)
tests/cuda/driver/run.sh  # the driver shim against a stand-in libcudart and the real one (needs CUDA_HOME headers)
scripts/setup-poly-rb.sh  # nfcpoly's Ruby: the mrbbc runtime and nfcast-rb in a shared library for lib/poly (one for both back ends; scripts compile with ruby + Prism 1.9.0)
scripts/setup-poly-lua.sh # Lua 5.4 built with C++ exceptions for lib/poly (Python uses the system python3-dev)
scripts/setup-poly-go.sh  # yaegi, a Go interpreter, in a cgo shared library for lib/poly (needs Go >= 1.24 and the Go module proxy; one library for both back ends)
tests/poly/run.sh         # nfcpoly: evaluate Ruby, Lua, Python, JavaScript, Go and ast from C++ with bound host objects, exceptions across the boundary, maps and a shared JSON document (also JSON5 and JSON Lines), protobuf without protoc, FlatBuffers without flatc, an ffi module (Path B and gcc; docs/notes/poly.md)
tests/poly/run.sh         # also tests/poly/sys.cpp: nfcpoly::bind_sys gives scripts raw Linux system calls, native library calls and native memory (docs/notes/poly.md, "System calls and the Win32 API")
tests/poly/win32.sh       # the Win32 half (win32_call; win32/win32_const with the metadata table): cross-compiled by MinGW-w64 and by Path B (--target=mingw64), run under Wine (x86_64 and i686)
tests/poly/linux-sys-check.sh   # regenerates the Linux tables of scripts/gen-poly-linux-sys.rb and checks them against the kernel's syscall_64.tbl
scripts/setup-poly-win32meta.sh # downloads Microsoft's Win32 metadata (pinned, sha256) and generates the table of win32/win32_const/win32_fn
tests/poly/win32meta-check.sh   # checks that table against MinGW-w64's headers and import libraries
POLY_PROGRAMS=sql tests/poly/run.sh # SQL run by nfcast's SQLite bytecode machine from Ruby, Lua, Python, JavaScript, Go and ast (docs/notes/poly.md, "SQL")
tests/ast/run.sh          # nfcast (lib/ast): the self-specializing AST interpreter with inlining of small functions and a tier for hot numeric kernels, checked against a real Lua 5.4, with the LuaJIT 3.0 syntax (both backends; docs/notes/ast.md, docs/notes/luajit.md)
tests/ast/tier_qbemir.sh  # nfcast's tier on its qbemir route (NFCAST_TIER_JIT=qbemir: a hot kernel's QBE IL compiled in the host by MIR, no assembler, linker or dlopen); run by tests/ast/run.sh, skipped without build/qbe-mir/libqbemir.so (docs/notes/ast.md, "In process through qbemir")
tests/nfcast-py/run.sh    # nfcast-py (lib/ast/py): a Python subset on heap frames whose calls a host function can suspend and resume, checked against CPython 3.14 and through its host API (docs/notes/nfcast-py.md)
tests/nfcast-js/run.sh    # nfcast-js (lib/ast/js): a JavaScript subset on heap frames for rpg-maker-clone's MV / MZ engine, checked against Node.js 22 and through its host API (docs/notes/nfcast-js.md)
tests/nfcast-cmake/run.sh # nfcast-cmake (lib/ast/cmake): the CMake language with a dependency graph (concurrent processes, inferred from their paths), layered variables and shared properties, checked against CMake 3.28 (docs/notes/nfcast-cmake.md)
tests/nfcast-nix/run.sh   # nfcast-nix (lib/ast/nix): the Nix language, evaluated lazily, checked through its host API; "nfcxx nix" evaluates with it (docs/notes/nfcast-nix.md)
scripts/sycl-build.rb prog.cpp -o prog  # SYCL 2020 subset (lib/sycl): kernels to WGSL, run through WebGPU; --cpu for plain loops (docs/notes/sycl-webgpu.md)
tests/sycl/run.sh         # SYCL programs on the host path and on WebGPU (Chromium/SwiftShader through Playwright), traps and refusals
scripts/elvm-build.rb prog.cpp -o prog.eir  # C/C++ to ELVM's EIR (Brainfuck, Whitespace, sed, TeX, ... through ELVM's elc); integers only (docs/notes/elvm.md)
tests/elvm/run.sh         # ELVM programs on tools/eir-run (or ELVM's eli with ELVM_ELI), printf, 64-bit arithmetic, classes, traps
scripts/setup-shokado.sh  # Shokado (3rd/shokado): bto-c, skd-llc; then scripts/sycl-build.rb --backend=shokado prog.cpp -o prog: kernels to Bento, compiled by Shokado to SPIR-V, run on Vulkan (docs/notes/sycl-shokado.md)
scripts/linux-qemu.sh     # minimal x86_64 Linux 6.8 (tinyconfig) + busybox initramfs, booted under qemu-system-x86_64; KCC=nfcc builds it with nfcc (docs/notes/linux-kernel.md)
./nfcxx --cosmo hello.c -o hello.com # Cosmopolitan: cosmocc (APE binary, runs on several OSes) via scripts/setup-cosmo.sh; C only so far (docs/notes/cosmo.md)
scripts/setup-layout-edg.sh # the class layout dump front end (-fdump-record-layouts, -fdump-lang-class=, /d1reportSingleClassLayout; docs/notes/layout-dump.md)
scripts/setup-pathb.sh    # Path B harness (own back end on EDG's IL); then tests/pathb{,-ir,-qbe}/run.sh (docs/notes/pathb-stage3.md)
./nfcxx -fdump-record-layouts x.cpp -o x # clang/gcc/MSVC class layout dumps (docs/notes/layout-dump.md); tests/layout/run.sh
./nfcxx -c a.cpp -o a.o; ./nfcxx a.o b.o -o x # separate compilation (docs/notes/multi-tu.md)
tests/multi-tu/run.sh     # several translation units sharing libstdc++ templates (both backends)
./nfcxx -O2 -flto -c a.cpp -o a.o; ./nfcxx -flto a.o b.o -o x # link-time optimization on Path B: the objects carry their IR, the link compiles them as one module (docs/notes/pathb-lto.md)
./nfcxx -O2 -flto -fno-fat-lto-objects -c a.cpp -o a.o # a slim object: the IR and the unit's symbols, no code (a tenth of the compile); only a -flto link can use it
./nfcxx -flto=thin a.o b.o -o x # ... without the merge: each unit compiled by itself with copies of the small functions it calls of the others; NFCXX_LTO_CACHE=DIR keeps the compiled code for the next link (also with -flto)
tests/lto/run.sh          # -flto: the IR merge on fixtures, C and C++ programs inlined across units, objects without IR, the fallbacks; on a Mac tests/lto/macos.sh
tests/ehshim/run.sh       # exceptions thrown by libstdc++ and std::exception_ptr (lib/ehshim, docs/notes/eh-shim.md)
scripts/setup-sqlite.sh    # SQLite 3.54.1 built with nfcc into build/sqlite (docs/notes/sqlite.md)
scripts/setup-zstd.rb      # zstd 1.5.7 built with nfcc into build/zstd (docs/notes/zstd.md)
scripts/setup-curl.rb      # libcurl with AWS-LC and nghttp2 for nfcxx nix, built with the host's compiler into build/curl (docs/notes/nix.md, "Downloads")
tests/sqlite/run.sh       # lib/sqlcache (a TTL key-value cache on SQLite) built with nfcxx on both backends
scripts/setup-sqlvm.sh    # SQLite with a one-instruction copy of its interpreter, for nfcast's SQL machine (build/sqlvm)
tests/ast/sqlvm/run.sh    # SQLite bytecode (VDBE) run on the nfcast machine, checked against sqlite3_step (both backends; docs/notes/ast.md, "SQLite bytecode")
./nfcxx -std=c++26 -freflection x.cpp -o x # C++26 static reflection (P2996, annotations) on both backends (docs/notes/reflection.md)
scripts/setup-angelscript.sh # AngelScript 2.38.0 built by g++ into build/angelscript, for lib/asbind
tests/angelscript/run.sh  # nfcasbind (lib/asbind): AngelScript registrations generated by reflection, run on both backends
scripts/setup-libclang-edg.sh # libclang's C API on the EDG front end: cpfe that lists declarations (docs/notes/libclang-edg.md)
scripts/build-libclang-edg.rb # build/libclang-edg/libclang-edg.so, a libclang-compatible shared library
tests/libclang-edg/run.sh # the library against the system libclang, through the C API and clang.cindex
ninja -C tools/gc7000         # build/gc7000: Vivante GC7000 shaders for yakogl: dis/asm, compile (GLSL via glslang), check (docs/notes/gc7000.md)
tests/gc7000/run.sh          # the assembler both ways and its refusals; YAKOGL_TREE=dir adds yakogl's tables and the compiler check
./nfcxx prog.php -o prog     # PHP 8.3 subset -> Path B IR -> QBE (tools/phpfe; also scripts/php-build.sh; docs/notes/php-pathb.md)
tests/phpfe/run.sh        # PHP programs against the php CLI: output, exit status, runtime errors, refusals
./nfcxx prog.ml -o prog      # OCaml: ocamlc 4.14 or OxCaml bytecode (the standard library too) -> Path B IR -> QBE, on OCaml's runtime (tools/ocamlbc; docs/notes/ocaml-pathb.md)
tests/ocamlbc/run.sh      # OCaml programs against ocamlrun: stdout, stderr, exit status, backtraces with -g (needs ocaml-nox 4.14, or OxCaml via OCAMLC)
scripts/setup-qbe-mir.sh  # qbemir: QBE IL to machine code in memory through MIR, no assembler or linker (docs/notes/qbe-mir.md)
tests/qbe-mir/run.sh      # QBE's own tests through qbemir (IL + c2mir-built drivers in one process)
tests/qbe-mir/cases.sh    # tests/cases/*.cpp (and tests/qbe-mir/cases): nfcxx (Path B) IL run in process by qbemir, exceptions included
tests/qbe-mir/eh-host.sh  # an exception thrown in qbemir-compiled code, caught by a g++-built caller
tests/qbe-mir/cache.sh    # qbemir's code cache (qbemir-run --cache DIR): a second run of each QBE test parses and compiles nothing
tests/qbe-mir/lex-boundary.sh  # QBE's buffered lexer: a keyword whose first letter is the last byte of a 64 KiB buffer
tests/qbe-mir/cache-trim.sh  # the code cache's bound (QBEMIR_CACHE_MAX): least recently used files deleted past it
tests/qbe-mir/gdb-jit.sh  # gdb names qbemir's functions in backtraces and breakpoints (GDB's JIT interface; skipped without gdb)
tests/qbe-mir/tierup.sh   # the sljit tier's hot functions compiled again by MIR while they run (QBEMIR_TIERUP): results, threads, exceptions
tests/qbe-mir/osr.sh      # on-stack replacement into MIR's code at a hot loop (QBEMIR_OSR=1), continuation functions and mid-function exits
tests/qbe-mir/tierprof.sh # what the sljit tier's profile gives a tier-up (callees inlined, indirect calls tested for their target, versions for arguments' values; QBEMIR_TIERINLINE, QBEMIR_TIERDEVIRT, QBEMIR_TIERVALUES); --bench measures it
```

Which workflow runs which test script: `docs/README.md`, "Status matrix".

`scripts/bc2cpp` lowers Ruby source and slot-based bytecode to Path B IR. See the supported input formats, setup
commands, and runtime examples in the [bc2cpp guide](docs/notes/mrbbc-pathb.md#compiling-ruby-with-bc2cpp).

License: nfcxx is MIT (`LICENSE`). Third-party code under `3rd/` and the SQLite and zstd bundles keep their own licenses.
