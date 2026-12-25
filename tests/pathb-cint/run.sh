#!/usr/bin/env bash
# GCC's integer _Complex types on Path B (docs/notes/pathb-cint.md): the programs' output compared with NAME.out (what gcc and g++
# print), calls between objects of gcc and ours, and the refusals of refused.txt. Reductions are in tests/pathb-omp (cintred.c).
#   tests/pathb-cint/run.sh
set -u
cd "$(dirname "$0")/../.." || exit 2
t=tests/pathb-cint
case "$(uname -s)-$(uname -m)" in
  Linux-x86_64|Linux-aarch64) ;;
  *) echo "pathb-cint: skipped (compared with gcc on x86-64 and arm64 Linux)"; exit 0 ;;
esac
[ -x build/pathb/cmake/bin/cpfe ] || { echo "pathb-cint: no Path B harness (scripts/setup-pathb.sh)" >&2; exit 2; }
w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
unset NFCXX_BACKEND
nf="./nfcxx --backend=pathb"

one() {      # SOURCE NAME FLAGS...
  local src=$1 name=$2 r std=; shift 2
  case $src in *.cpp) std=-std=gnu++17 ;; esac
  if ! $nf $std "$@" "$t/$src" -o "$w/$name" > "$w/$name.log" 2>&1; then r="FAIL $name: build: $(tail -3 "$w/$name.log")"
  elif [ -s "$w/$name.log" ]; then r="FAIL $name: messages: $(head -3 "$w/$name.log")"
  elif ! timeout 60 "$w/$name" > "$w/$name.txt" 2>&1; then r="FAIL $name: exit status, $(tail -2 "$w/$name.txt")"
  elif ! diff "$t/${src%.*}.out" "$w/$name.txt" > "$w/$name.diff"; then r="FAIL $name: $(head -6 "$w/$name.diff")"
  else r="ok $name"; fi
  echo "$r" > "$w/$name.result"
}
abi() {      # O: the calls of abi2.c into abi1.c, each compiled by gcc (g) and by us (n)
  local o=$1 f p r="ok abi-O$1"
  mkdir -p "$w/abi$o"
  for f in 1 2; do
    gcc -w -O"$o" -c "$t/abi$f.c" -o "$w/abi$o/g$f.o" && $nf -w -O"$o" -c "$t/abi$f.c" -o "$w/abi$o/n$f.o" > "$w/abi$o/log" 2>&1 ||
      { echo "FAIL abi-O$o: build of abi$f.c: $(tail -3 "$w/abi$o/log")" > "$w/abi-$o.result"; return; }
  done
  for p in "g n" "n g" "n n"; do
    set -- $p
    $nf "$w/abi$o/${1}1.o" "$w/abi$o/${2}2.o" -o "$w/abi$o/p" > "$w/abi$o/log" 2>&1 && "$w/abi$o/p" > "$w/abi$o/txt" 2>&1 &&
      diff "$t/abi.out" "$w/abi$o/txt" > "$w/abi$o/diff" || { r="FAIL abi-O$o ($p): $(tail -3 "$w/abi$o/log") $(head -6 "$w/abi$o/diff" 2>&1)"; break; }
  done
  echo "$r" > "$w/abi-$o.result"
}
refused() {      # N EXT TEXT PROGRAM
  local r="ok refused-$1"
  echo "$4" > "$w/r$1.$2"
  if $nf -w -c "$w/r$1.$2" -o "$w/r$1.o" > "$w/r$1.log" 2>&1; then r="FAIL refused-$1: compiled: $4"
  elif ! tr -s ' \n' '  ' < "$w/r$1.log" | grep -qF "$3"; then r="FAIL refused-$1: not \"$3\": $(head -3 "$w/r$1.log")"; fi
  echo "$r" > "$w/refused-$1.result"
}
limit() { while [ "$(jobs -rp | wc -l)" -ge "$(nproc)" ]; do wait -n; done; }

for f in cint.c cintconst.cpp cintcxx.cpp mixed.cpp literals.cpp; do
  for o in 0 1 2; do limit; one $f "${f%.*}-O$o" -O$o & done
done
limit; one cint.c debug -O0 -g &
limit; one cint.c asan -O1 -fsanitize=address &
for o in 0 2; do limit; abi $o & done
n=0
while IFS= read -r line; do
  case $line in '#'*|'') continue ;; esac
  n=$((n + 1)); rest=${line#* | }; limit; refused $n "${line%% | *}" "${rest%% | *}" "${rest#* | }" &
done < $t/refused.txt
wait
cat "$w"/*.result
bad=$(cat "$w"/*.result | grep -c '^FAIL')
echo "pathb-cint: $(cat "$w"/*.result | grep -c '^ok') ok, $bad failed"
[ "$bad" = 0 ]
