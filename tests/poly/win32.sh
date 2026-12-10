#!/usr/bin/env bash
# The Windows half of lib/poly/nfcpoly_sys.cpp (win32_call, win32_last_error, LoadLibrary / GetProcAddress, FormatMessage):
# tests/poly/sys.cpp with the Lua backend, cross-compiled by MinGW-w64's g++ (nfcxx has no Windows target) and run under Wine.
# The Lua source is the one scripts/setup-poly-lua.sh fetches (its pin), compiled here by MinGW: ldo.c as C++, the rest as C,
# as that script does. See docs/notes/poly.md, "System calls and the Win32 API".
#   WIN32_ARCHS="x86_64 i686"   the targets (default: both). i686 is where WINAPI is __stdcall, so the call passes exactly
#                               the arguments given; it needs 32-bit Wine to run (a SKIP line when it cannot start)
#   WINE=wine                   the Wine to run the programs with
# With the table of scripts/setup-poly-win32meta.sh (Microsoft's win32metadata) it also checks win32, win32_const and win32_fn.
# Prints a SKIP line and exits 0 when MinGW-w64, Wine or the Lua source are missing
# (apt-get install g++-mingw-w64-x86-64-posix g++-mingw-w64-i686-posix wine64).
cd "$(dirname "$0")/../.."
archs=${WIN32_ARCHS:-"x86_64 i686"}
wine=${WINE:-wine}
command -v "$wine" >/dev/null || { echo "SKIP poly win32: $wine not found (apt-get install wine64)"; exit 0; }
if [ ! -f build/poly-lua/src/lua.h ]; then
  if [ ! -x build/edg/bin/eccp ] || ! NFCXX_BACKEND=gcc scripts/setup-poly-lua.sh >/dev/null 2>&1 || [ ! -f build/poly-lua/src/lua.h ]; then
    echo "SKIP poly win32: no Lua source (scripts/setup-poly-lua.sh fetches it from GitHub)"; exit 0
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
for arch in $archs; do
  cxx=$arch-w64-mingw32-g++-posix; cc=$arch-w64-mingw32-gcc-posix
  command -v $cxx >/dev/null || cxx=$arch-w64-mingw32-g++
  command -v $cc >/dev/null || cc=$arch-w64-mingw32-gcc
  if ! command -v $cxx >/dev/null || ! command -v $cc >/dev/null; then
    echo "SKIP poly win32 $arch: $arch-w64-mingw32-g++ not found (apt-get install g++-mingw-w64-${arch/_/-}-posix)"; continue
  fi
  obj=$tmp/$arch; mkdir -p "$obj"; objs=(); bad=0
  printf 'extern "C" {\n#include "ldo.c"\n}\n' > "$obj/ldo-cxx.cpp"
  for f in "$src"/l*.c; do
    case $(basename "$f") in lua.c|luac.c|ltests.c|onelua.c|linit.c|liolib.c|loslib.c|loadlib.c|ldblib.c|ldo.c) continue ;; esac
    $cc -O1 -c "$f" -o "$obj/$(basename "$f" .c).o" || bad=1
    objs+=("$obj/$(basename "$f" .c).o")
  done
  $cxx -O1 -I "$src" -c "$obj/ldo-cxx.cpp" -o "$obj/ldo.o" || bad=1
  objs+=("$obj/ldo.o")
  if [ $bad = 0 ] && [ ${#meta[@]} -gt 0 ] && ! $cc -O0 -c -I lib/poly "${meta[1]}" -o "$obj/meta.o"; then bad=1; fi
  if [ $bad = 0 ] && ! $cxx -std=c++17 -O1 -DTEST_LUA ${meta[0]:+"${meta[0]}"} -I lib/poly -I "$src" tests/poly/sys.cpp lib/poly/nfcpoly.cpp \
         lib/poly/nfcpoly_lua.cpp lib/poly/nfcpoly_sys.cpp "${objs[@]}" ${meta[0]:+"$obj/meta.o"} -static -o "$obj/sys.exe"; then
    bad=1
  fi
  if [ $bad = 1 ]; then echo "FAIL poly win32 $arch (build)"; fail=1; continue; fi
  out=$(run_wine "$obj/sys.exe" 2>&1); rc=$?
  if [ $rc = 0 ]; then
    echo "ok   poly win32 $arch [lua$metamsg]: $(tail -1 <<<"$out")"
  elif [ $arch = i686 ] && ! grep -q 'checks' <<<"$out"; then
    echo "SKIP poly win32 $arch: built, but Wine cannot run a 32-bit program here ($(head -1 <<<"$out"))"
  else
    echo "FAIL poly win32 $arch [lua]"; head -40 <<<"$out"; fail=1
  fi
done
exit $fail
