#!/usr/bin/env bash
# Typecheck a Lean 4 file (verifying all proofs), export ENTRY_DECL via LeanPathB,
# lower through lean_lower -> pathb-qbe-emit.rb -> QBE -> cc, and run it.
#
# Usage: scripts/lean-pathb-run.sh [-o OUT | -l OUT | -s DIR | -c DIR] FILE.lean ENTRY_DECL [ARGS...]
#   -o OUT  keep the program as OUT instead of running it (ARGS are then not allowed)
#   -l OUT  build a shared library OUT from the module and the runtime, without the driver, for a host program:
#           ENTRY_DECL must be a `String -> String` function, which the host calls through leanrt_call_string
#           (tests/lean-pathb/runtime/leanrt.h)
#   -s DIR  like -l, but stop before the C compiler: write to DIR the module's assembly (for this machine's
#           architecture), the runtime's sources and a build.sh that makes the shared library from them. For
#           building the library where there is a C compiler but no Lean, Ruby or QBE (a manylinux container).
#   -c DIR  like -s, but the module is written as portable C (scripts/lean-pathb-c-emit.rb) and the runtime is built
#           without its POSIX-only parts: for targets QBE has no assembly for, or none that was ever run -- macOS,
#           Windows, WebAssembly. The same DIR builds on all of them; see its build.sh for the flags.
#   ARGS    the command line of the program (a `main : List String -> IO _` entry reads them)
set -euo pipefail
out_bin=
out_lib=
out_src=
out_c=
if [ "${1:-}" = -o ]; then
  out_bin=${2:?-o needs a path}
  shift 2
elif [ "${1:-}" = -l ]; then
  out_lib=${2:?-l needs a path}
  out_bin=$out_lib
  shift 2
elif [ "${1:-}" = -s ]; then
  out_src=${2:?-s needs a directory}
  out_bin=$out_src
  shift 2
elif [ "${1:-}" = -c ]; then
  out_c=${2:?-c needs a directory}
  out_bin=$out_c
  shift 2
fi
if [ "$#" -lt 2 ] || { [ -n "$out_bin" ] && [ "$#" -ne 2 ]; }; then
  echo "usage: $0 [-o OUT | -l OUT | -s DIR | -c DIR] FILE.lean ENTRY_DECL [ARGS...]" >&2
  exit 2
fi
src_file=$1
entry=$2
shift 2
root="$(cd "$(dirname "$0")/.." && pwd)"
qbe=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")}
if [ ! -x "$qbe" ]; then
  echo "error: no code generator (QBE=path, or tools/pathb-cg, which scripts/pathb-cg.rb builds)" >&2
  exit 1
fi

# LEANPATHB_WORK=DIR keeps the intermediate files (out.lcnf, out.ir, ...) there: function K of the lowered module is
# the K-th `(fun NAME` of out.lcnf, counting from 0, which is how a `leanf_K` in a backtrace gets its Lean name.
if [ -n "${LEANPATHB_WORK:-}" ]; then
  work=$LEANPATHB_WORK
  mkdir -p "$work"
else
  work=$(mktemp -d "${TMPDIR:-/tmp}/lean-pathb-run-XXXXXX")
  trap 'rm -rf "$work"' EXIT
fi

if [ "${LEANPATHB_SKIP_LAKE:-0}" != 1 ]; then
  (cd "$root/lean" && lake build LeanPathB >/dev/null)
fi
lean_path="$root/lean/.lake/build/lib/lean"

# Typecheck the source (including all proofs/theorems) and export ENTRY_DECL.
cat "$src_file" > "$work/Run.lean"
cat >> "$work/Run.lean" <<EOF

#eval LeanPathB.Export.exportLeanPathB #[\`$entry] "$work/out.lcnf"
EOF
if ! grep -q '^import LeanPathB' "$work/Run.lean"; then
  sed -i '1i import LeanPathB' "$work/Run.lean"
fi

# The exporter's shared library needs those of the modules it imports (the proved lowering, lean/PathBProved), which
# are beside it: the dynamic linker finds them by name.
# (Lake builds one library per precompiled module, in lib/lean, and one for PathBProved, in lib: in import order.)
dynlib_flag=()
lake_lib="$root/lean/.lake/build/lib"
for lib in "$lake_lib/libnfcxx__lean_PathBProved.so" "$lean_path/nfcxx__lean_LeanPathB_Compat.so" \
    "$lean_path/nfcxx__lean_LeanPathB_Proved.so" "$lean_path/nfcxx__lean_LeanPathB_Export.so"; do
  if [ -f "$lib" ]; then dynlib_flag+=(--load-dynlib="$lib"); fi
done
# Lean reports its errors on stdout (a refusal of the exporter among them): show them when it fails.
if ! LD_LIBRARY_PATH="$lake_lib:$lean_path${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" LEAN_PATH="$lean_path" lean "${dynlib_flag[@]}" "$work/Run.lean" >"$work/lean.log" 2>&1; then
  cat "$work/lean.log" >&2
  exit 1
fi

# The built tools are kept between runs, each under a name that carries a hash of what it was built from (the
# sources, the headers they include, and the flags): two checkouts with different sources, or one checkout switched
# to another branch, never pick up each other's objects. (They used to be keyed by modification time alone, so a
# runtime built from another worktree was used whenever it was the newer file.)
cache="${TMPDIR:-/tmp}/lean-pathb-cache-$(id -u)"
mkdir -p "$cache"
# cache_key FLAGS FILE...: a hash of the flags and of the files' contents.
cache_key() {
  local flags=$1; shift
  if command -v sha256sum >/dev/null 2>&1; then { printf '%s\n' "$flags"; cat "$@"; } | sha256sum | cut -c1-16
  elif command -v shasum >/dev/null 2>&1; then { printf '%s\n' "$flags"; cat "$@"; } | shasum -a 256 | cut -c1-16
  else { printf '%s\n' "$flags"; cat "$@"; } | cksum | tr ' ' '-'
  fi
}
rt="$root/tests/lean-pathb/runtime"
cc_id=$(cc --version 2>/dev/null | head -n 1 || true)
cxx_id=$(c++ --version 2>/dev/null | head -n 1 || true)
lower_flags="-std=c++17 -O2"
lower_bin="$cache/lean_lower.$(cache_key "$cxx_id $lower_flags" "$root"/tools/lean/lean_lower*.cpp "$root"/tools/lean/*.hpp)"
if [ ! -x "$lower_bin" ]; then
  c++ $lower_flags -o "$lower_bin.tmp.$$" "$root/tools/lean/lean_lower.cpp" "$root/tools/lean/lean_lower_main.cpp"
  mv -f "$lower_bin.tmp.$$" "$lower_bin"
fi
gmp_cflags=""; gmp_ld=""
if [ "${LEANPATHB_GMP:-1}" != 0 ] && echo '#include <gmp.h>
int main(void){return 0;}' | cc -E - -o /dev/null 2>/dev/null; then
  gmp_cflags="-DLEANRT_HAVE_GMP"; gmp_ld="-lgmp"
fi
leanrt_flags="-std=c99 -O2 $gmp_cflags"
leanrt_key=$(cache_key "$cc_id $leanrt_flags" "$rt/leanrt.c" "$rt/leanrt.h" "$root/tools/common/nfc_rc.h")
leanrt_obj="$cache/leanrt.$leanrt_key.o"
driver_flags="-std=c99 -O2 -pthread $gmp_cflags"
driver_obj="$cache/driver.$(cache_key "$cc_id $driver_flags" "$rt/driver.c" "$rt/leanrt.h").o"
if [ ! -f "$leanrt_obj" ]; then
  cc $leanrt_flags -c -o "$leanrt_obj.tmp.$$" "$rt/leanrt.c"
  mv -f "$leanrt_obj.tmp.$$" "$leanrt_obj"
fi
if [ ! -f "$driver_obj" ]; then
  cc $driver_flags -c -o "$driver_obj.tmp.$$" "$rt/driver.c"
  mv -f "$driver_obj.tmp.$$" "$driver_obj"
fi

ruby_bin=${RUBY:-}
yjit_check='exit(defined?(RubyVM::YJIT) && RubyVM::YJIT.enabled? ? 0 : 1)'
if [ -z "$ruby_bin" ]; then
  if ruby --yjit -e "$yjit_check" 2>/dev/null; then
    ruby_bin=ruby
  else
    for r in /nix/store/*-ruby-4.*/bin/ruby /nix/store/*-ruby-3.*/bin/ruby; do
      [ -x "$r" ] && "$r" --yjit -e "$yjit_check" 2>/dev/null && { ruby_bin=$r; break; }
    done
    [ -n "$ruby_bin" ] || ruby_bin=ruby
  fi
fi
ruby_yjit=""
"$ruby_bin" --yjit -e "$yjit_check" 2>/dev/null && ruby_yjit="--yjit"

if [ -n "$out_c" ]; then
  # No 8-byte reads of the runtime's own tables (LEAN_PATHB_PORTABLE), then C instead of QBE.
  LEAN_PATHB_PORTABLE=1 "$lower_bin" "$work/out.lcnf" > "$work/out.ir"
  mkdir -p "$out_c/tests/lean-pathb/runtime" "$out_c/tools/common"
  "$ruby_bin" "$root/scripts/lean-pathb-c-emit.rb" "$work/out.ir" > "$out_c/module.c"
  cp "$root/tests/lean-pathb/runtime/leanrt.c" "$root/tests/lean-pathb/runtime/leanrt.h" "$out_c/tests/lean-pathb/runtime/"
  cp "$root/tools/common/nfc_rc.h" "$out_c/tools/common/"
  cat > "$out_c/build.sh" <<'BUILD'
#!/bin/sh
# Usage: build.sh OUT -- the shared library (OUT.so, OUT.dylib, OUT.dll: the name decides nothing) from the C beside
# this script (nfcxx scripts/lean-pathb-run.sh -c). Two files, standard C:
#   module.c                              the lowered module
#   tests/lean-pathb/runtime/leanrt.c     the runtime, with -DLEANRT_PORTABLE
# CC, CFLAGS and LDFLAGS are honoured, so the same script cross-compiles: for Windows,
#   CC=x86_64-w64-mingw32-gcc ./build.sh onnx_autograd.dll
# and for WebAssembly add -DLEANRT_NO_THREADS to CFLAGS (the call then runs on the caller's stack). As a side module
# for Pyodide 0.28 or later, whose main module uses WebAssembly exceptions (this is what was run, with ctypes):
#   EM="-fwasm-exceptions -sSUPPORT_LONGJMP=wasm"
#   CC=emcc CFLAGS="-DLEANRT_NO_THREADS $EM" \
#     LDFLAGS="-sSIDE_MODULE=2 $EM -sEXPORTED_FUNCTIONS=_leanrt_call_string,_leanrt_free_string,_leanrt_last_panic" \
#     ./build.sh libonnx_autograd.so
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cc=${CC:-cc}
inc="-I$here/tests/lean-pathb/runtime"
case "$(uname -s 2>/dev/null || echo unknown)" in
  Darwin) shared=-dynamiclib ;;
  *) shared=-shared ;;
esac
# -pthread where the call's thread is a POSIX one: not without threads, and not for Windows, where it is a Win32
# thread and the flag would make the DLL depend on libwinpthread.
threads=-pthread
case " ${CFLAGS:-} " in *" -DLEANRT_NO_THREADS "*) threads= ;; esac
winlibs=
case "$($cc -dumpmachine 2>/dev/null || true)" in
  *mingw*|*windows*) threads=; winlibs=-static-libgcc ;;  # no libgcc_s DLL beside ours either
  *wasm*) threads= ;;
esac
# -O1: the module is large and its code is already lowered; the runtime gets -O2.
$cc -std=c99 -O1 -fPIC -DLEANRT_PORTABLE ${CFLAGS:-} $inc -c -o "$here/module.o" "$here/module.c"
$cc -std=c99 -O2 -fPIC -DLEANRT_PORTABLE ${CFLAGS:-} $inc -c -o "$here/leanrt.o" "$here/tests/lean-pathb/runtime/leanrt.c"
$cc $shared -o "$1" "$here/module.o" "$here/leanrt.o" ${LDFLAGS:-} $winlibs $threads -lm
BUILD
  chmod +x "$out_c/build.sh"
  exit 0
fi
"$lower_bin" "$work/out.lcnf" > "$work/out.ir"
"$ruby_bin" $ruby_yjit "$root/scripts/pathb-qbe-emit.rb" --inline-copies "$work/out.ir" > "$work/out.ssa"
"$qbe" "$work/out.ssa" > "$work/out.s"
if [ -n "$out_src" ]; then
  # The runtime keeps its place relative to the helper header it includes.
  mkdir -p "$out_src/tests/lean-pathb/runtime" "$out_src/tools/common"
  cp "$work/out.s" "$out_src/module.s"
  cp "$root/tests/lean-pathb/runtime/leanrt.c" "$root/tests/lean-pathb/runtime/leanrt.h" "$out_src/tests/lean-pathb/runtime/"
  cp "$root/tools/common/nfc_rc.h" "$out_src/tools/common/"
  cat > "$out_src/build.sh" <<'BUILD'
#!/bin/sh
# Usage: build.sh OUT.so -- the shared library from the assembly and runtime beside this script (see
# nfcxx scripts/lean-pathb-run.sh -s). GMP is not used: numbers beyond a machine word are not needed by a module
# built this way unless it says so.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
${CC:-cc} -std=c99 -O2 -fPIC -c -o "$here/leanrt.o" "$here/tests/lean-pathb/runtime/leanrt.c"
${CC:-cc} -shared -fPIC -Wl,-Bsymbolic -o "$1" "$here/module.s" "$here/leanrt.o" -ldl -pthread -lm
BUILD
  chmod +x "$out_src/build.sh"
  uname -m > "$out_src/ARCH"
  exit 0
fi
if [ -n "$out_lib" ]; then
  # The runtime as position-independent code; -Bsymbolic binds the module's calls to its own runtime, which the
  # QBE assembly (direct calls and RIP-relative data) needs in a shared object.
  leanrt_pic="$cache/leanrt.$leanrt_key.pic.o"
  if [ ! -f "$leanrt_pic" ]; then
    cc $leanrt_flags -fPIC -c -o "$leanrt_pic.tmp.$$" "$rt/leanrt.c"
    mv -f "$leanrt_pic.tmp.$$" "$leanrt_pic"
  fi
  cc -shared -fPIC -Wl,-Bsymbolic -o "$work/out.so" "$work/out.s" "$leanrt_pic" $gmp_ld -ldl -pthread -lm
  mv -f "$work/out.so" "$out_lib"
  exit 0
fi
cc -rdynamic -o "$work/out.bin" "$work/out.s" "$leanrt_obj" "$driver_obj" $gmp_ld -ldl -pthread -lm
if [ -n "$out_bin" ]; then
  mv -f "$work/out.bin" "$out_bin"
  exit 0
fi
"$work/out.bin" "$@"
