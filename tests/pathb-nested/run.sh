#!/usr/bin/env bash
# GCC's nested functions in C on Path B (docs/notes/pathb-nested.md): nested.c compared with nested.out (what gcc prints), and the
# refusals of refused.txt. Those with OpenMP are in tests/pathb-omp (nested.c).
#   tests/pathb-nested/run.sh
set -u
cd "$(dirname "$0")/../.." || exit 2
t=tests/pathb-nested
case "$(uname -s)-$(uname -m)" in
  Linux-x86_64|Linux-aarch64) ;;
  *) echo "pathb-nested: skipped (a nested function's address needs x86-64 or arm64 Linux)"; exit 0 ;;
esac
[ -x build/pathb/cmake/bin/cpfe ] || { echo "pathb-nested: no Path B harness (scripts/setup-pathb.sh)" >&2; exit 2; }
w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
unset NFCXX_BACKEND

one() {      # NAME FLAGS...
  local name=$1 r; shift
  if ! ./nfcxx --backend=pathb "$@" $t/nested.c -o "$w/$name" > "$w/$name.log" 2>&1; then r="FAIL $name: build: $(tail -3 "$w/$name.log")"
  elif [ -s "$w/$name.log" ]; then r="FAIL $name: messages: $(head -3 "$w/$name.log")"
  elif ! timeout 60 "$w/$name" > "$w/$name.txt" 2>&1; then r="FAIL $name: exit status, $(tail -2 "$w/$name.txt")"
  elif ! diff $t/nested.out "$w/$name.txt" > "$w/$name.diff"; then r="FAIL $name: $(head -6 "$w/$name.diff")"
  else r="ok $name"; fi
  echo "$r" > "$w/$name.result"
}
refused() {      # N TEXT PROGRAM
  local r="ok refused-$1"
  echo "$3" > "$w/r$1.c"
  if ./nfcxx --backend=pathb -w -c "$w/r$1.c" -o "$w/r$1.o" > "$w/r$1.log" 2>&1; then r="FAIL refused-$1: compiled: $3"
  elif ! tr -s ' \n' '  ' < "$w/r$1.log" | grep -qF "$2"; then r="FAIL refused-$1: not \"$2\": $(head -3 "$w/r$1.log")"; fi
  echo "$r" > "$w/refused-$1.result"
}
limit() { while [ "$(jobs -rp | wc -l)" -ge "$(nproc)" ]; do wait -n; done; }

for o in 0 1 2; do limit; one "O$o" -O$o & done
limit; one debug -O0 -g &
limit; one nopie -O2 -fno-pie -no-pie &
limit; one asan -O1 -fsanitize=address &
[ "$(uname -m)" = x86_64 ] && { limit; one lto -O2 -flto & }
n=0
while IFS= read -r line; do
  case $line in '#'*|'') continue ;; esac
  n=$((n + 1)); limit; refused $n "${line%% | *}" "${line#* | }" &
done < $t/refused.txt
wait
cat "$w"/*.result
bad=$(cat "$w"/*.result | grep -c '^FAIL')
echo "pathb-nested: $(cat "$w"/*.result | grep -c '^ok') ok, $bad failed"
[ "$bad" = 0 ]
