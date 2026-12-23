#!/usr/bin/env bash
# nfcast-js, the JavaScript-subset interpreter in lib/ast/js (docs/notes/nfcast-js.md), built with the host C++ compiler ($CXX,
# default c++; the engine is plain C++17):
#   - driver.cpp runs every tests/nfcast-js/cases/*.js; its stdout must equal the .out next to it, which Node.js wrote
#     (tests/nfcast-js/regen.sh). Each program runs twice: as is, and collecting at every safe point (NFCAST_JS_GC_STRESS=1),
#     which must not change the output
#   - the same for tests/nfcast-js/modules/main.mjs, run as a module
#   - tests/nfcast-js/once/*.js: the same comparison, run once (too long to collect at every safe point)
#   - the same for tests/nfcast-js/newer/after_reference.js: built-ins that Node.js does not have yet, its output checked by hand
#   - deep.py runs long and deep programs on a 256 KiB C stack: they answer or are refused, and do not crash
#   - host.cpp checks the host API: natives, host objects, calls into JavaScript and back, errors, pinned values
#   NFCAST_JS_SANITIZE=1   builds with -fsanitize=address,undefined
#   NFCAST_JS_NARAKU=0     builds without naraku's Unicode tables even when 3rd/naraku is there (no \p{...})
#   NFCAST_JS_FLAGS="..."  extra compiler flags, e.g. -m32
#   NFCAST_JS_KEEP=DIR     leaves the built driver and host test in DIR
cd "$(dirname "$0")/../.."
CXX=${CXX:-c++}
flags=(-std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -I lib/ast/js)
read -ra extra <<< "${NFCAST_JS_FLAGS:-}"; flags+=("${extra[@]}")
# \p{...} in regular expressions takes naraku's Unicode tables: built in when the submodule is checked out.
naraku=3rd/naraku/src/encoding/charset/generated/char_prop_range_unicode.h
[ -f "$naraku" ] && [ "${NFCAST_JS_NARAKU:-1}" = 1 ] && flags+=(-DNFCAST_JS_NARAKU -I 3rd/naraku)
[ "${NFCAST_JS_SANITIZE:-0}" = 1 ] && flags+=(-O1 -fsanitize=address,undefined -fno-omit-frame-pointer)
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
objs=(); pids=()
jobs=$(nproc 2>/dev/null || echo 4); [ "$jobs" -gt 8 ] && jobs=8
for f in lib/ast/js/*.cpp tests/nfcast-js/driver.cpp tests/nfcast-js/host.cpp; do
  o=$tmp/$(basename "$f" .cpp).o; objs+=("$o")
  while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.05; done
  ("$CXX" "${flags[@]}" -c "$f" -o "$o" > "$o.log" 2>&1) & pids+=($!)
done
for p in "${pids[@]}"; do wait "$p" || fail=1; done
if [ $fail = 1 ]; then echo "FAIL nfcast-js (build)"; cat "$tmp"/*.log | head -40; exit 1; fi
cat "$tmp"/*.log | head -40
engine=(); for o in "${objs[@]}"; do case $(basename "$o") in driver.o|host.o) ;; *) engine+=("$o") ;; esac; done
"$CXX" "${flags[@]}" "${engine[@]}" "$tmp/driver.o" -o "$tmp/driver" && "$CXX" "${flags[@]}" "${engine[@]}" "$tmp/host.o" -o "$tmp/host" ||
  { echo "FAIL nfcast-js (link)"; exit 1; }
[ -n "${NFCAST_JS_KEEP:-}" ] && mkdir -p "$NFCAST_JS_KEEP" && cp "$tmp/driver" "$tmp/host" "$NFCAST_JS_KEEP/"
n=0
for js in tests/nfcast-js/cases/*.js; do  # several at a time; each writes what it has to say to a log of its own
  name=$(basename "$js" .js)
  for stress in 0 1; do
    while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.02; done
    (if ! (cd tests/nfcast-js/cases && NFCAST_JS_GC_STRESS=$stress "$tmp/driver" "$name.js" > "$tmp/$name.$stress.out" 2> "$tmp/$name.$stress.err") ||
       ! cmp -s "$tmp/$name.$stress.out" "tests/nfcast-js/cases/$name.out"; then
      echo "FAIL nfcast-js case $name (gc stress $stress)"; diff "tests/nfcast-js/cases/$name.out" "$tmp/$name.$stress.out" | head -10
      head -5 "$tmp/$name.$stress.err"
    fi) > "$tmp/$name.$stress.case" 2>&1 &
  done
  n=$((n + 1))
done
wait
if [ -n "$(cat "$tmp"/*.case)" ]; then cat "$tmp"/*.case; fail=1; fi
[ $fail = 0 ] && echo "ok   nfcast-js: $n programs equal to Node.js (plain, and with a collection at every safe point)"
if [ -f "$naraku" ] && [ "${NFCAST_JS_NARAKU:-1}" = 1 ]; then  # what needs naraku's tables
  for js in tests/nfcast-js/unicode/*.js; do
    name=$(basename "$js" .js)
    if ! (cd tests/nfcast-js/unicode && "$tmp/driver" "$name.js" > "$tmp/$name.out" 2> "$tmp/$name.err") ||
       ! cmp -s "$tmp/$name.out" "tests/nfcast-js/unicode/$name.out"; then
      echo "FAIL nfcast-js unicode $name"; diff "tests/nfcast-js/unicode/$name.out" "$tmp/$name.out" | head -10
      head -5 "$tmp/$name.err"; fail=1
    else
      echo "ok   nfcast-js: $name with naraku's Unicode tables"
    fi
  done
fi
for js in tests/nfcast-js/once/*.js; do  # large tables of cases, equal to Node.js too, without the collecting run
  name=$(basename "$js" .js)
  if "$tmp/driver" "$js" 2>&1 | cmp -s - "tests/nfcast-js/once/$name.out"; then echo "ok   nfcast-js $name"
  else echo "FAIL nfcast-js $name"; "$tmp/driver" "$js" 2>&1 | diff "tests/nfcast-js/once/$name.out" - | head -10; fail=1; fi
done
for stress in 0 1; do  # built-ins the reference Node.js does not have yet: an output checked by hand
  if ! (cd tests/nfcast-js/newer && NFCAST_JS_GC_STRESS=$stress "$tmp/driver" after_reference.js > "$tmp/newer.$stress.out" 2> "$tmp/newer.$stress.err") ||
     ! cmp -s "$tmp/newer.$stress.out" tests/nfcast-js/newer/after_reference.out; then
    echo "FAIL nfcast-js newer built-ins (gc stress $stress)"; diff tests/nfcast-js/newer/after_reference.out "$tmp/newer.$stress.out" | head -10
    head -5 "$tmp/newer.$stress.err"; fail=1
  else
    echo "ok   nfcast-js newer built-ins (gc stress $stress)"
  fi
done
for stress in 0 1; do  # modules: main.mjs and what it imports
  if ! (cd tests/nfcast-js/modules && NFCAST_JS_GC_STRESS=$stress "$tmp/driver" /dev/null --module main.mjs > "$tmp/modules.$stress.out" 2> "$tmp/modules.$stress.err") ||
     ! cmp -s "$tmp/modules.$stress.out" tests/nfcast-js/modules/main.out; then
    echo "FAIL nfcast-js modules (gc stress $stress)"; diff tests/nfcast-js/modules/main.out "$tmp/modules.$stress.out" | head -10
    head -5 "$tmp/modules.$stress.err"; fail=1
  else
    echo "ok   nfcast-js modules (gc stress $stress)"
  fi
done
# long and deep programs on a small C stack (not under the sanitizers, whose frames are several times larger)
if [ "${NFCAST_JS_SANITIZE:-0}" != 1 ]; then python3 tests/nfcast-js/deep.py "$tmp/driver" || fail=1; fi
for stress in 0 1; do
  if NFCAST_JS_GC_STRESS=$stress "$tmp/host" > "$tmp/host.$stress.out" 2>&1; then
    echo "ok   nfcast-js host (gc stress $stress): $(tail -1 "$tmp/host.$stress.out")"
  else
    echo "FAIL nfcast-js host (gc stress $stress)"; head -30 "$tmp/host.$stress.out"; fail=1
  fi
done
exit $fail
