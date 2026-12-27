# EDG Native Precompiled Headers on Path B

Path B's EDG front end (`build/pathb/cmake/bin/cpfe`) supports EDG's native mmap-backed precompiled headers (`--create_pch` / `--use_pch`).

## Build configuration (`scripts/setup-pathb.sh`)

Two changes make EDG native PCH work reliably on modern Linux/macOS hosts and across CMake's multi-directory layout:

1. **Fixed-address mmap (`USE_FIXED_ADDRESS_FOR_MMAP=1`, `FIXED_ADDRESS_FOR_MMAP=0x1000000000ULL`)** in `cpfe.cmakedef` for native hosts. Without a fixed virtual base, Linux ASLR causes `memory usage conflict with precompiled header file` (and even with ASLR disabled, kernel top-down `mmap` holes near `ld.so` can collide with `MAP_FIXED_NOREPLACE`). EDG automatically falls back to system-assigned addresses if the fixed base is unavailable.
2. **Primary source directory check skipped for `--preinclude` PCHs (`pch.c`)**. EDG's `curr_dir_matches()` checks that `directory_of(primary_source_file_name)` matches between `--create_pch` and `--use_pch`. When a PCH is created via `--preinclude` (as in CMake's `target_precompile_headers`, where `cmake_pch.hxx.gch` lives in the build directory and is shared by `.cpp` files in arbitrary source subdirectories), relative includes inside the preincluded header resolve against the header's own directory, so the check is skipped when `preinclude_file_list != NULL`.
3. **No-emit back-end mode (`NFCXX_PATHB_MODE=none` in `be/nfcxx_be.c`)**. When creating a PCH (`--no-emit`), `back_end()` returns immediately without dumping IL or lowering IR.

## Usage

- **Automatic CMake / GCC-style PCH (`scripts/nfcxx-pch.rb`)**:
  ```sh
  nfcxx -x c++-header -c pre.hpp -o pre.hpp.gch   # creates an EDG PCH at pre.hpp.gch
  nfcxx -include pre.hpp main.cpp -o main         # auto-loads pre.hpp.gch via --use_pch
  ```
  The same works for C headers with `nfcc -x c-header` and `nfcc -include`. Set `NFCXX_NO_PCH=1` to disable both creation and automatic reuse.
- **Explicit Path B flags (`scripts/pathb-dump.rb`, `scripts/pathb-cc.rb`)**:
  - `--create-pch=FILE` (or `--create_pch=FILE`): run the front end only (`--no-emit`) and write an EDG PCH to `FILE`.
  - `--use-pch=FILE` (or `--use_pch=FILE`): load the EDG PCH from `FILE`.
  - `--pch-verbose` (or `--pch_verbose`): print EDG's `"creating/using precompiled header file"` diagnostics (suppressed with `--no_pch_messages` by default).

## Measured `cpfe` wall-time speedup (x86-64 Linux, C++23, libstdc++ 15)

| Workload | No PCH | `--use_pch` | Speedup | PCH size |
| --- | --- | --- | --- | --- |
| `<vector>`, `<string>`, `<algorithm>`, `<iostream>` (`main.cpp` using STL) | 0.497 s | 0.319 s | 1.56x | 138.6 MB |
| `<vector>`, `<string>`, `<algorithm>`, `<iostream>` (small TU) | 0.627 s | 0.307 s | 2.04x | 138.6 MB |
| 10 heavy STL headers (`<vector>` .. `<regex>`, `<thread>`, `<chrono>`, `<sstream>`) | 0.782 s | 0.470 s | 1.66x | 254.3 MB |

Tests: `tests/pathb-pch/run.sh`, `tests/cxx-driver/run.sh`.
