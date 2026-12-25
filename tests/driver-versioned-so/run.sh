#!/bin/bash
# A shared library with a version in its name (libf.so.1.2.3, as CMake names it on the link line) is a link input, not a source, on every
# route of the driver, beside an object and beside a source.   bash tests/driver-versioned-so/run.sh
repo=$(cd "$(dirname "$0")/../.." && pwd -P)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export repo tmp; cd "$tmp" || exit 1
echo 'int f() { return 3; }' > f.cpp
echo 'int f(); int main() { return f(); }' > m.cpp
g++ -shared -fPIC f.cpp -o libf.so.1.2.3 && g++ -c m.cpp -o m.o || exit 1
one() {
  local out x; x=$(mktemp -u "$tmp/x.XXXXXX")
  out=$("$repo/nfcxx" $1 -o "$x" "-Wl,-rpath,$tmp" "$2" 2>&1); [ ! -x "$x" ] || "$x"
  if [ $? = 3 ] && [ -z "$out" ]; then echo "ok   $1 ${2##*/}"; else echo "FAIL $1 $2: $(head -3 <<<"$out")"; fi
}
export -f one
for b in pathb gcc; do for m in m.o m.cpp "-g m.cpp" "-flto m.o" "-flto m.cpp"; do
  printf '%s\0' "--backend=$b $m" libf.so.1.2.3 "--backend=$b $m" "$tmp/libf.so.1.2.3"
done; done | xargs -0 -n 2 -P "${JOBS:-2}" bash -c 'one "$@"' _ > log 2>&1
grep -v '^ok' log
pass=$(grep -c '^ok' log); echo "driver-versioned-so: $pass passed, $((20 - pass)) failed"
[ "$pass" = 20 ]
