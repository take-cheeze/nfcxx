#!/usr/bin/env bash
# Path B for Windows x64 (scripts/pathb-cc.rb --target=mingw64, docs/notes/pathb-windows.md): the programs of tests/pathb-qbe/cases,
# tests/cases and tests/pathb-qbe/multi with an `// EXPECT: N` line, compiled by pathb-cc, linked by MinGW-w64's g++ with the
# runtime archive (scripts/pathb-ldrt.rb --target=mingw64) and run under Wine.
#
# The programs are written for Linux (LP64), so a program that does not give N is judged against MinGW's own g++: the same exit
# status is "as gcc" (a long of 4 bytes, no weak null references ...), and one that g++ does not build is not applicable. What is
# left must be in tests/pathb-windows/known.txt (NAME, what happens, why) or it fails.
#
# Usage: tests/pathb-windows/run.sh [--shared] [--lto=full|parts|thin|slim] [NAME ...]     NAME: a part of a case's path
#   --shared   link against MinGW's DLLs (libstdc++-6.dll ...) instead of -static
#   --lto=MODE link-time optimization (docs/notes/pathb-lto.md): the units, and one more so that a program of one unit is
#              merged too, are compiled with --lto and linked by scripts/pathb-lto.rb --run. A program whose units were not
#              merged fails. slim: as full, from objects without code (-fno-fat-lto-objects).
#   JOBS=N, WINE=wine, NFCXX_PATHB_AS=gas|qbe-as (scripts/pathb-cc.rb), KEEP=DIR (the objects and logs)
# SKIP (exit 0) without MinGW-w64 (apt-get install g++-mingw-w64-x86-64-posix), Wine (wine64) or the Path B front end with its
# mingw64 target. PATHB_WINDOWS_REQUIRE=1 (CI, .github/workflows/pathb-windows.yml): a failure instead.
set -uo pipefail
cd "$(dirname "$0")/../.."
cxx=x86_64-w64-mingw32-g++
skip() {
  [ "${PATHB_WINDOWS_REQUIRE:-0}" = 1 ] && { echo "FAIL pathb-windows: $1 (PATHB_WINDOWS_REQUIRE=1)"; exit 1; }
  echo "SKIP pathb-windows: $1"; exit 0
}
command -v $cxx > /dev/null || skip "$cxx not found (apt-get install g++-mingw-w64-x86-64-posix)"
wine=${WINE:-}
for w in wine wine64 /usr/lib/wine/wine64; do [ -n "$wine" ] || ! command -v "$w" > /dev/null || wine=$w; done
[ -n "$wine" ] || skip "wine not found (apt-get install wine64)"
[ -x build/pathb/cmake/bin/cpfe ] && [ -x build/qbe/qbe ] || skip "no Path B front end or QBE (scripts/setup-pathb.sh, scripts/setup-qbe.sh)"

shared=0; [ "${1:-}" = --shared ] && { shared=1; shift; }
lto=; case "${1:-}" in --lto=full | --lto=parts | --lto=thin | --lto=slim) lto=${1#--lto=}; shift ;; --*) echo "run.sh: unknown option $1" >&2; exit 2 ;; esac
tmp=${KEEP:-$(mktemp -d)}; mkdir -p "$tmp"; tmp=$(cd "$tmp" && pwd)
prefix=$tmp/wineprefix
# a minimal environment: see tests/poly/win32.sh
run_wine() { env -i PATH=/usr/local/bin:/usr/bin:/bin HOME="$tmp" WINEPREFIX="$prefix" WINEPATH="${dlls:-}" WINEDEBUG=-all timeout -k 5 60 "$wine" "$@"; }
cleanup() {
  env -i PATH=/usr/local/bin:/usr/bin:/bin:/usr/lib/wine HOME="$tmp" WINEPREFIX="$prefix" wineserver -k > /dev/null 2>&1
  [ -n "${KEEP:-}" ] || rm -rf "$tmp"
}
trap cleanup EXIT

printf 'int main() { return 7; }\n' > "$tmp/probe.cpp"
$cxx -static -o "$tmp/probe.exe" "$tmp/probe.cpp" || exit 1
run_wine "$tmp/probe.exe" > /dev/null 2>&1; [ $? = 7 ] || skip "$wine cannot run a program here"
printf 'int main() { return sizeof(long); }\n' > "$tmp/probe2.cpp"
if ! scripts/pathb-cc.rb --target=mingw64 -c "$tmp/probe2.cpp" -o "$tmp/probe2.o" 2> "$tmp/probe2.log"; then
  grep -qi 'mingw64' "$tmp/probe2.log" && skip "this front end has no mingw64 target: $(head -1 "$tmp/probe2.log")"
  cat "$tmp/probe2.log"; echo "FAIL pathb-windows: the probe does not compile"; exit 1
fi
ldrt=$(scripts/pathb-ldrt.rb --target=mingw64) || { echo "FAIL pathb-windows: scripts/pathb-ldrt.rb --target=mingw64"; exit 1; }

link=(-static); dlls=
if [ $shared = 1 ]; then
  link=()
  for d in libstdc++-6.dll libwinpthread-1.dll; do
    p=$(dirname "$($cxx -print-file-name="$d")"); [ "$p" != . ] && dlls="$dlls;Z:$p"
  done
fi

cc=(scripts/pathb-cc.rb --target=mingw64) ld=($cxx)
if [ -n "$lto" ]; then
  cc+=(--lto); ld=(ruby scripts/pathb-lto.rb --run -- $cxx)
  export NFCXX_LTO_VERBOSE=1 NFCXX_LTO_PARTITIONS=0
  [ "$lto" = parts ] && export NFCXX_LTO_PARTITIONS=3 NFCXX_LTO_PART_MIN=1
  [ "$lto" = slim ] && cc+=(--lto-slim)
  [ "$lto" = thin ] && export NFCXX_LTO_MODE=thin
fi

known() { awk -F'|' -v n="$1" '!/^#/ && $1 ~ "^" n " *$" { print $2 "|" $3 }' tests/pathb-windows/known.txt; }

# one <case.cpp or directory of units>: prints one result line
one() {
  local t=$1 name d objs=() gobjs=() want fl std f o got why= gcc_got k srcs
  name=${t#tests/}; name=${name%.cpp}; d=$tmp/$(tr / _ <<< "$name"); mkdir -p "$d"
  if [ -d "$t" ]; then srcs=("$t"/*.cpp); else srcs=("$t"); fi
  want=$(sed -n 's,^// EXPECT: *\(-*[0-9]*\).*,\1,p' "${srcs[@]}" | head -1); [ -n "$want" ] || return 0
  want=$((want & 255))
  std=$(sed -n 's,^// STD: *\(c++[0-9]*\).*,-std=\1,p' "${srcs[@]}" | head -1); std=${std:--std=c++23}
  fl=$(sed -n 's,^// NFCXX-FLAGS: *,,p' "${srcs[@]}" | head -1)
  for f in "${srcs[@]}"; do
    o=$d/$(basename "$f" .cpp).o; objs+=("$o")
    # shellcheck disable=SC2086
    "${cc[@]}" $std $fl -c "$f" -o "$o" > "$o.log" 2>&1 || { why="not compiled: $(grep -m1 -iE 'error|refus|cannot' "$o.log" | cut -c1-160)"; break; }
  done
  if [ -n "$lto" ]; then
    printf 'extern "C" int nfcxx_lto_other(int x) { return x + 1; }\n' > "$d/lto_other.cpp"; objs+=("$d/lto_other.o")
    # shellcheck disable=SC2086
    "${cc[@]}" $std $fl -c "$d/lto_other.cpp" -o "$d/lto_other.o" > "$d/lto_other.log" 2>&1 || why="${why:-the second unit is not compiled}"
  fi
  # a C unit is the other side of the calling convention: MinGW's gcc compiles it
  if [ -d "$t" ]; then
    for f in "$t"/*.c; do
      [ -e "$f" ] || continue
      o=$d/c_$(basename "$f" .c).o; objs+=("$o"); gobjs+=("$o")
      x86_64-w64-mingw32-gcc -O1 -w -c "$f" -o "$o" || why="$f: MinGW gcc"
    done
  fi
  if [ -z "$why" ]; then
    if "${ld[@]}" "${objs[@]}" ${link[@]+"${link[@]}"} -o "$d/p.exe" "$ldrt" -latomic -lquadmath 2> "$d/ld.log"; then
      # --lto: the units were merged, but for a kind of unit that the merge leaves alone (it links by its own code)
      if [ -n "$lto" ] && { grep -qE 'did not compile|not done|failed' "$d/ld.log" ||
         ! grep -qE ': (merged|compiled with its imports)$|left as it is \((a file-scope asm|an ifunc)' "$d/ld.log"; }; then
        echo "FAIL     $name: not merged: $(grep -m1 -E 'did not compile|not done|failed|left as' "$d/ld.log" | cut -c1-200)"; rm -f "$d"/*.exe; return 0
      fi
      run_wine "$d/p.exe" > "$d/out" 2> "$d/err"; got=$?
      [ $got = $want ] && { echo "ok       $name"; rm -f "$d"/*.exe; return 0; }
      why="exit $got, EXPECT $want"
      # --lto: the same objects by their own code are the first thing to compare with
      if [ -n "$lto" ] && [ "$lto" != slim ] && $cxx "${objs[@]}" ${link[@]+"${link[@]}"} -o "$d/plain.exe" "$ldrt" -latomic -lquadmath 2> /dev/null; then
        run_wine "$d/plain.exe" > "$d/pout" 2>&1; k=$?
        [ $k = $got ] || { echo "FAIL     $name: $why; the same objects without the link step's optimization give $k"; rm -f "$d"/*.exe; return 0; }
      fi
    else
      why="link: $(grep -m1 -oE 'undefined reference.*|multiple definition.*' "$d/ld.log")"
    fi
  fi
  k=$(known "$name")
  if [ -n "$k" ]; then echo "known    $name: $why ($(cut -d'|' -f2 <<< "$k" | sed 's/^ *//'))"; return 0; fi
  if ! $cxx "$std" -w -O1 "${srcs[@]}" ${gobjs[@]+"${gobjs[@]}"} -static -o "$d/g.exe" 2> "$d/g.log"; then echo "n/a      $name: $why; MinGW g++ does not build it"; return 0; fi
  run_wine "$d/g.exe" > "$d/gout" 2>&1; gcc_got=$?
  if [ "${got:-none}" = $gcc_got ]; then echo "as gcc   $name: $why, and so does MinGW g++"; else
    # the program's last lines too, on the one line that a result has
    echo "FAIL     $name: $why; MinGW g++ gives $gcc_got; output: $(tail -qn 3 "$d/out" "$d/err" 2>/dev/null | tr -d '\r' | tr '\n' '|' | cut -c1-300)"
  fi
  rm -f "$d"/*.exe
}

cases=()
for t in tests/pathb-qbe/cases/*.cpp tests/cases/*.cpp tests/pathb-qbe/multi/*/; do
  t=${t%/}
  [ $# = 0 ] && { cases+=("$t"); continue; }
  for n in "$@"; do [[ $t == *"$n"* ]] && { cases+=("$t"); break; }; done
done
[ ${#cases[@]} -gt 0 ] || { echo "FAIL pathb-windows: no case matches $*"; exit 1; }
jobs=${JOBS:-$(nproc)}
for t in "${cases[@]}"; do
  while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do wait -n; done
  one "$t" >> "$tmp/results" &
done
wait
sort "$tmp/results" | grep -v '^ok ' || true
n() { grep -c "^$1" "$tmp/results"; }
echo "pathb-windows: $(wc -l < "$tmp/results") programs: $(n 'ok ') ok, $(n 'as gcc') as MinGW g++, $(n n/a) not applicable, $(n known) known, $(n FAIL) failed"
[ "$(n FAIL)" = 0 ] && [ "$(n 'ok ')" -gt 0 ]
