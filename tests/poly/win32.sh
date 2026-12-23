#!/usr/bin/env bash
# The Windows half of lib/poly/nfcpoly_sys.cpp (win32_call, win32_last_error, LoadLibrary / GetProcAddress, FormatMessage):
# tests/poly/sys.cpp with the Lua backend, cross-compiled for Windows and run under Wine: by MinGW-w64's g++, and on x86_64
# also by nfcxx's Path B (scripts/pathb-cc.rb --target=mingw64, docs/notes/pathb-windows.md), which compiles the host, the
# library and Lua; MinGW-w64 assembles and links. The Lua source is the one scripts/setup-poly-lua.sh fetches (its pin):
# ldo.c as C++, the rest as C, as that script does. See docs/notes/poly.md, "System calls and the Win32 API".
#   WIN32_ARCHS="x86_64 i686"   the targets (default: both). i686 is where WINAPI is __stdcall, so the call passes exactly
#                               the arguments given; it needs 32-bit Wine to run (a SKIP line when it cannot start)
#   WIN32_COMPILERS="gcc pathb" the compilers (default: both). pathb is x86_64 only and needs the Path B harness
#                               (scripts/setup-pathb.sh, with MinGW-w64 installed) and QBE (scripts/setup-qbe.sh); a SKIP line
#                               without them. The metadata table (6 MB of generated C data) is compiled by MinGW's gcc.
#   NFCXX_JOBS=N                the Path B compilations run N at a time (default: the number of CPUs)
#   WINE=wine                   the Wine to run the programs with
# With the table of scripts/setup-poly-win32meta.sh (Microsoft's win32metadata) it also checks win32, win32_const and win32_fn.
# Prints a SKIP line and exits 0 when MinGW-w64, Wine or the Lua source are missing
# (apt-get install g++-mingw-w64-x86-64-posix g++-mingw-w64-i686-posix wine64).
cd "$(dirname "$0")/../.."
archs=${WIN32_ARCHS:-"x86_64 i686"}
# skip WHY: nothing can run. PATHB_WINDOWS_REQUIRE=1 (CI): a missing tool is a failure instead.
require=0; [ "${PATHB_WINDOWS_REQUIRE:-0}" = 1 ] && require=1
skip() {
  [ $require = 1 ] && { echo "FAIL poly win32: $1 (PATHB_WINDOWS_REQUIRE=1)"; exit 1; }
  echo "SKIP poly win32: $1"; exit 0
}
# Ubuntu's wine64 package without wine has no command on PATH
wine=${WINE:-}
for w in wine wine64 /usr/lib/wine/wine64; do [ -n "$wine" ] || ! command -v "$w" >/dev/null || wine=$w; done
command -v "${wine:=wine}" >/dev/null || skip "$wine not found (apt-get install wine64)"
if [ ! -f build/poly-lua/src/lua.h ]; then
  if [ ! -x build/edg/bin/eccp ] || ! NFCXX_BACKEND=gcc scripts/setup-poly-lua.sh >/dev/null 2>&1 || [ ! -f build/poly-lua/src/lua.h ]; then
    skip "no Lua source (scripts/setup-poly-lua.sh fetches it from GitHub)"
  fi
fi
src=build/poly-lua/src
# The Win32 API as data (win32, win32_const, win32_fn): the table scripts/setup-poly-win32meta.sh generates from Microsoft's
# win32metadata. Without it (no network for the first download) the program is built without those functions.
meta=(); metamsg=""
out=$(scripts/setup-poly-win32meta.sh 2>&1); rc=$?
if [ $rc = 0 ] && [ -f build/poly-win32meta/nfcpoly_win32_meta.c ]; then
  meta=(-DNFCPOLY_SYS_WIN32_META build/poly-win32meta/nfcpoly_win32_meta.c); metamsg=" + win32metadata"
elif [ $rc = 3 ]; then
  echo "SKIP poly win32 metadata: $(tail -1 <<<"$out" | sed 's/^setup-poly-win32meta: //'); the Win32 table checks are left out"
else
  echo "FAIL poly win32 metadata (setup-poly-win32meta.sh)"; tail -20 <<<"$out"; exit 1
fi
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
prefix=${WINEPREFIX:-$tmp/wineprefix}
# Wine runs with a minimal environment: Wine 9.0 aborted in __wine_main ("free(): invalid pointer") with the environment of
# a cloud session's shell, and ran with this one.
run_wine() { env -i PATH=/usr/local/bin:/usr/bin:/bin HOME="$tmp" WINEPREFIX="$prefix" WINEDEBUG=-all "$wine" "$@"; }
compilers=${WIN32_COMPILERS:-"gcc pathb"}
jobs=${NFCXX_JOBS:-$(nproc 2>/dev/null || echo 4)}
lua_srcs=()
for f in "$src"/l*.c; do
  case $(basename "$f") in lua.c|luac.c|ltests.c|onelua.c|linit.c|liolib.c|loslib.c|loadlib.c|ldblib.c|ldo.c) continue ;; esac
  lua_srcs+=("$f")
done
cxx_srcs=(tests/poly/sys.cpp lib/poly/nfcpoly.cpp lib/poly/nfcpoly_lua.cpp lib/poly/nfcpoly_sys.cpp)
# Path B (x86_64): each source to an object with scripts/pathb-cc.rb --target=mingw64, NFCXX_JOBS at a time. A failure prints
# the compiler's message. The status is 0 when every object was built.
pathb_build() {
  local obj=$1 f o list=$obj/pathb.list
  : > "$list"
  for f in "${lua_srcs[@]}"; do printf '%s\t%s\t\n' "$f" "$obj/$(basename "$f" .c).o" >> "$list"; done
  printf '%s\t%s\t-std=c++17 -I %s\n' "$obj/ldo-cxx.cpp" "$obj/ldo.o" "$src" >> "$list"
  for f in "${cxx_srcs[@]}"; do
    printf '%s\t%s\t-std=c++17 -DTEST_LUA %s -I lib/poly -I %s\n' "$f" "$obj/pb-$(basename "$f" .cpp).o" "${meta[0]}" "$src" >> "$list"
  done
  # shellcheck disable=SC2016
  tr '\n' '\0' < "$list" | xargs -0 -P "$jobs" -n 1 bash -c '
    IFS=$'"'"'\t'"'"' read -r f o opts <<<"$1"
    # shellcheck disable=SC2086
    if ! out=$(scripts/pathb-cc.rb --target=mingw64 $opts "$f" -o "$o" 2>&1); then
      echo "pathb-cc: $f:"; head -20 <<<"$out"; exit 1
    fi' _
}
for arch in $archs; do
  cxx=$arch-w64-mingw32-g++-posix; cc=$arch-w64-mingw32-gcc-posix
  command -v $cxx >/dev/null || cxx=$arch-w64-mingw32-g++
  command -v $cc >/dev/null || cc=$arch-w64-mingw32-gcc
  if ! command -v $cxx >/dev/null || ! command -v $cc >/dev/null; then
    echo "SKIP poly win32 $arch: $arch-w64-mingw32-g++ not found (apt-get install g++-mingw-w64-${arch/_/-}-posix)"; fail=$((fail | require)); continue
  fi
  for comp in $compilers; do
    obj=$tmp/$arch-$comp; mkdir -p "$obj"; objs=(); bad=0; tag=$arch
    printf 'extern "C" {\n#include "ldo.c"\n}\n' > "$obj/ldo-cxx.cpp"
    if [ ${#meta[@]} -gt 0 ] && ! $cc -O0 -c -I lib/poly "${meta[1]}" -o "$obj/meta.o"; then bad=1; fi
    case $comp in
      gcc)
        for f in "${lua_srcs[@]}"; do
          $cc -O1 -c "$f" -o "$obj/$(basename "$f" .c).o" || bad=1
          objs+=("$obj/$(basename "$f" .c).o")
        done
        $cxx -O1 -I "$src" -c "$obj/ldo-cxx.cpp" -o "$obj/ldo.o" || bad=1
        objs+=("$obj/ldo.o")
        if [ $bad = 0 ] && ! $cxx -std=c++17 -O1 -DTEST_LUA ${meta[0]:+"${meta[0]}"} -I lib/poly -I "$src" "${cxx_srcs[@]}" "${objs[@]}" \
               ${meta[0]:+"$obj/meta.o"} -static -o "$obj/sys.exe"; then
          bad=1
        fi ;;
      pathb)
        tag="$arch pathb"
        if [ "$arch" != x86_64 ]; then continue; fi
        if [ ! -x build/pathb/cmake/bin/cpfe ] || [ ! -x build/qbe/qbe ] || [ ! -f build/pathb/edg-base/lib_mingw64/predefined_macros.txt ]; then
          echo "SKIP poly win32 $tag: no Path B harness for mingw64 (scripts/setup-pathb.sh with MinGW-w64 installed, scripts/setup-qbe.sh)"
          fail=$((fail | require)); continue
        fi
        if [ $bad = 0 ] && ! pathb_build "$obj"; then bad=1; fi
        if [ $bad = 0 ]; then
          for f in "${lua_srcs[@]}"; do objs+=("$obj/$(basename "$f" .c).o"); done
          for f in "${cxx_srcs[@]}"; do objs+=("$obj/pb-$(basename "$f" .cpp).o"); done
          $cxx "${objs[@]}" "$obj/ldo.o" ${meta[0]:+"$obj/meta.o"} -static -o "$obj/sys.exe" || bad=1
        fi ;;
      *) echo "FAIL poly win32: unknown compiler '$comp' in WIN32_COMPILERS (gcc or pathb)"; fail=1; continue ;;
    esac
    if [ $bad = 1 ]; then echo "FAIL poly win32 $tag (build)"; fail=1; continue; fi
    out=$(run_wine "$obj/sys.exe" 2>&1); rc=$?
    if [ $rc = 0 ]; then
      echo "ok   poly win32 $tag [lua$metamsg]: $(tail -1 <<<"$out")"
    elif [ $arch = i686 ] && ! grep -q 'checks' <<<"$out"; then
      echo "SKIP poly win32 $tag: built, but Wine cannot run a 32-bit program here ($(head -1 <<<"$out"))"
    else
      echo "FAIL poly win32 $tag [lua]"; head -40 <<<"$out"; fail=1
    fi
  done
done
exit $fail
