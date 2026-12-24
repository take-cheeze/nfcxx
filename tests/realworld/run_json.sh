#!/usr/bin/env bash
# Real-world check: nlohmann/json (MIT, single header json.hpp) at a pinned upstream release, built with nfcxx on
# the hosted path (not --freestanding). tests/realworld/json_main.cpp (one translation unit) parses, mutates,
# dumps with indentation, iterates, round-trips (text, CBOR, MessagePack), converts a user struct with
# to_json/from_json, and provokes parse/type/out_of_range exceptions. Its whole output is compared byte for byte
# with the host g++ build of the same program. The source is cloned into build/realworld, not vendored.
# On Path B json_main.cpp and json_unit2.cpp are also built as two units with -flto and -flto=thin (docs/notes/pathb-lto.md).
#   NFCXX_BACKEND=gcc|pathb|qbe   (default: gcc pathb)
cd "$(dirname "$0")/../.."
root=$PWD; work=$root/build/realworld
pin=55f93686c01528224f448c19128836e7df245f72   # nlohmann/json tag v3.12.0
src=$work/json
if [ ! -d "$src/.git" ]; then
  mkdir -p "$src" && git -C "$src" init -q &&
    git -C "$src" remote add origin https://github.com/nlohmann/json || exit 1
fi
if [ "$(git -C "$src" rev-parse -q --verify "$pin^{commit}" 2>/dev/null)" != "$pin" ]; then
  git -C "$src" fetch -q --depth 1 origin "$pin" || { echo "SKIP json: fetch failed"; exit 0; }
fi
git -C "$src" checkout -q "$pin" || { echo "FAIL json: checkout $pin failed"; exit 1; }

backends=${NFCXX_BACKEND:-"gcc pathb"}
inc=$src/single_include
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
host=${NFCXX_CXX:-g++}
if ! "$host" -std=c++17 -I"$inc" "$root/tests/realworld/json_main.cpp" -o "$tmp/host" 2>"$tmp/host.err"; then
  echo "FAIL json: host $host build"; grep error "$tmp/host.err" | head -5; exit 1
fi
"$tmp/host" > "$tmp/host.out" 2>&1 || { echo "FAIL json: host run exit $?"; exit 1; }
for b in $backends; do
  if ! out=$(NFCXX_BACKEND=$b "$root/nfcxx" -I"$inc" "$root/tests/realworld/json_main.cpp" -o "$tmp/j-$b" 2>&1); then
    echo "FAIL $b json (build)"; grep -E "error|undefined reference" <<<"$out" | head -5; fail=1; continue
  fi
  "$tmp/j-$b" > "$tmp/run-$b.out" 2>&1; got=$?
  if [ $got -ne 0 ]; then echo "FAIL $b json: exit $got"; tail -3 "$tmp/run-$b.out"; fail=1; continue; fi
  if cmp -s "$tmp/host.out" "$tmp/run-$b.out"; then echo "ok   $b json ($(wc -l < "$tmp/host.out") lines match host $host)"
  else echo "FAIL $b json: output differs from host"; diff "$tmp/host.out" "$tmp/run-$b.out" | head -10; fail=1; fi
  [ "$b" = pathb ] || continue
  "$host" -std=c++17 -I"$inc" -Dmain=json_main -c tests/realworld/json_main.cpp -o "$tmp/h1.o" & p1=$!
  "$host" -std=c++17 -I"$inc" -c tests/realworld/json_unit2.cpp -o "$tmp/h2.o" & p2=$!
  NFCXX_BACKEND=$b ./nfcxx -flto -I"$inc" -Dmain=json_main -c tests/realworld/json_main.cpp -o "$tmp/u1.o" 2>"$tmp/u1.err" & p3=$!
  NFCXX_BACKEND=$b ./nfcxx -flto -I"$inc" -c tests/realworld/json_unit2.cpp -o "$tmp/u2.o" 2>"$tmp/u2.err" & p4=$!
  for p in $p1 $p2 $p3 $p4; do wait "$p" || { echo "FAIL $b json -flto: compile: $(grep -h -m1 error "$tmp"/u?.err)"; fail=1; }; done
  "$host" "$tmp/h1.o" "$tmp/h2.o" -o "$tmp/host2" && "$tmp/host2" > "$tmp/host2.out" 2>&1 || { echo "FAIL json: two units, host"; fail=1; }
  for l in -flto -flto=thin; do
    out=$(NFCXX_BACKEND=$b NFCXX_LTO_VERBOSE=1 ./nfcxx $l "$tmp/u1.o" "$tmp/u2.o" -o "$tmp/j$l" 2>&1)
    "$tmp/j$l" > "$tmp/run$l.out" 2>&1; got=$?
    if [ $got -eq 0 ] && [ "$(grep -c ': merged$\|: compiled with its imports$' <<<"$out")" = 2 ] && cmp -s "$tmp/host2.out" "$tmp/run$l.out"; then echo "ok   $b json $l (2 units)"
    else echo "FAIL $b json $l: exit $got"; tail -5 <<<"$out"; diff "$tmp/host2.out" "$tmp/run$l.out" | head -5; fail=1; fi
  done
done
exit $fail
