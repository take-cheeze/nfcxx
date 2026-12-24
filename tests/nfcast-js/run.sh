#!/usr/bin/env bash
# nfcast-js, the JavaScript-subset interpreter in lib/ast/js (docs/notes/nfcast-js.md), built with the host C++ compiler ($CXX,
# default c++; the engine is plain C++17):
#   - driver.cpp runs every tests/nfcast-js/cases/*.js; its stdout must equal the .out next to it, which Node.js wrote
#     (tests/nfcast-js/regen.sh). Each program runs twice: as is, and collecting at every safe point (NFCAST_JS_GC_STRESS=1),
#     which must not change the output
#   - the same for tests/nfcast-js/modules/main.mjs, run as a module
#   - tests/nfcast-js/once/*.js: the same comparison, run once (too long to collect at every safe point)
#   - the same for tests/nfcast-js/newer/*.js: built-ins that Node.js does not have yet, its output checked by hand
#   - deep.py runs long and deep programs on a 256 KiB C stack: they answer or are refused, and do not crash
#   - host.cpp checks the host API: natives, host objects, calls into JavaScript and back, errors, pinned values
#   NFCAST_JS_SANITIZE=1   builds with -fsanitize=address,undefined
#   NFCAST_JS_NARAKU=0     builds without naraku's Unicode tables even when 3rd/naraku is there (no \p{...})
#   NFCAST_JS_FLAGS="..."  extra compiler flags, e.g. -m32
#   NFCAST_JS_AOT=1        runs the programs, the built-ins and the modules lowered to C++ by tools/nfcast-js-aot, a third time
#                          with the evaluator taking three entries in four (NFCAST_JS_AOT_STRESS), and aot/ (see there)
#   NFCAST_JS_KEEP=DIR     leaves the built driver and host test in DIR
cd "$(dirname "$0")/../.."
CXX=${CXX:-c++}
export TZ=UTC
flags=(-std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -I lib/ast/js)
read -ra extra <<< "${NFCAST_JS_FLAGS:-}"; flags+=("${extra[@]}")
# \p{...} in regular expressions takes naraku's Unicode tables: built in when the submodule is checked out.
naraku=3rd/naraku/src/encoding/charset/generated/char_prop_range_unicode.h
[ -f "$naraku" ] && [ "${NFCAST_JS_NARAKU:-1}" = 1 ] && flags+=(-DNFCAST_JS_NARAKU -I 3rd/naraku)
[ "${NFCAST_JS_SANITIZE:-0}" = 1 ] && flags+=(-O1 -fsanitize=address,undefined -fno-omit-frame-pointer)
table_opt=-O1  # with the sanitizers GCC takes minutes to optimize a large lowered function
[ "${NFCAST_JS_SANITIZE:-0}" = 1 ] && table_opt=-O0
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
objs=()
# A background job that fails leaves $tmp/failed (not `wait PID`: process ids come round again on a busy machine).
jobs=$(nproc 2>/dev/null || echo 4); [ "$jobs" -gt 8 ] && jobs=8
for f in lib/ast/js/*.cpp tests/nfcast-js/driver.cpp tests/nfcast-js/host.cpp; do
  o=$tmp/$(basename "$f" .cpp).o; objs+=("$o")
  while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.05; done
  ("$CXX" "${flags[@]}" -c "$f" -o "$o" > "$o.log" 2>&1 || touch "$tmp/failed") &
done
wait; [ -e "$tmp/failed" ] && fail=1
if [ $fail = 1 ]; then echo "FAIL nfcast-js (build)"; cat "$tmp"/*.log | head -40; exit 1; fi
cat "$tmp"/*.log | head -40
engine=(); for o in "${objs[@]}"; do case $(basename "$o") in driver.o|host.o) ;; *) engine+=("$o") ;; esac; done
modes=("0 0" "1 0"); tables=()
if [ "${NFCAST_JS_AOT:-0}" = 1 ]; then  # one table for the built-ins and one for each program, compiled side by side
  modes+=("0 1" "1 7")
  "$CXX" "${flags[@]}" -c tools/nfcast-js-aot/nfcast_js_aot_gen.cpp -o "$tmp/gen.o" && "$CXX" "${flags[@]}" "${engine[@]}" "$tmp/gen.o" -o "$tmp/gen" ||
    { echo "FAIL nfcast-js (building nfcast-js-aot)"; exit 1; }
  mkdir "$tmp/aot"; names=()
  for seed in 1 2 3; do python3 tests/nfcast-js/aot/fuzz.py $seed 20 > "$tmp/fuzz$seed.js"; done
  for js in "" tests/nfcast-js/cases/*.js tests/nfcast-js/newer/*.js tests/nfcast-js/modules/*.mjs tests/nfcast-js/aot/*.js "$tmp"/fuzz*.js; do
    [ "$js" = tests/nfcast-js/aot/edited.js ] && continue  # lowered from original.js
    t=t${#names[@]}; names+=("$t"); tables+=("$tmp/aot/$t.o")
    while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.05; done
    ( { if [ -n "$js" ]; then "$tmp/gen" --all --name "$t" "$js"; else "$tmp/gen" --all --prelude --name "$t"; fi; } > "$tmp/aot/$t.cpp" &&
      "$CXX" "${flags[@]}" -g0 "$table_opt" -c "$tmp/aot/$t.cpp" -o "$tmp/aot/$t.o") > "$tmp/aot/$t.log" 2>&1 || touch "$tmp/failed" &
  done
  wait; [ -e "$tmp/failed" ] && fail=1
  { echo '#include "nfcast_js_aot.hpp"'; for t in "${names[@]}"; do echo "extern const nfcast::js::AotTable $t;"; done
    echo 'void register_aot_tables() {'; for t in "${names[@]}"; do echo "  nfcast::js::aot_register($t);"; done; echo '}'; } > "$tmp/aot/all.cpp"
  "$CXX" "${flags[@]}" -c "$tmp/aot/all.cpp" -o "$tmp/aot/all.o" && "$CXX" "${flags[@]}" -DNFCAST_JS_AOT -c tests/nfcast-js/driver.cpp -o "$tmp/driver.o" || fail=1
  tables+=("$tmp/aot/all.o")
  if [ $fail = 1 ]; then echo "FAIL nfcast-js (lowered code)"; cat "$tmp"/aot/*.log | head -40; exit 1; fi
  cat "$tmp"/aot/*.log | head -40
fi
"$CXX" "${flags[@]}" "${engine[@]}" "$tmp/driver.o" "${tables[@]}" -o "$tmp/driver" && "$CXX" "${flags[@]}" "${engine[@]}" "$tmp/host.o" -o "$tmp/host" ||
  { echo "FAIL nfcast-js (link)"; exit 1; }
[ -n "${NFCAST_JS_KEEP:-}" ] && mkdir -p "$NFCAST_JS_KEEP" && cp "$tmp/driver" "$tmp/host" "$NFCAST_JS_KEEP/"
one_case() {  # NAME STRESS AOT_STRESS
  local out=$tmp/$1.$2.$3
  if ! (cd tests/nfcast-js/cases && NFCAST_JS_GC_STRESS=$2 NFCAST_JS_AOT_STRESS=$3 "$tmp/driver" "$1.js" > "$out.out" 2> "$out.err") ||
     ! cmp -s "$out.out" "tests/nfcast-js/cases/$1.out"; then
    echo "FAIL nfcast-js case $1 (gc stress $2, aot stress $3)"; diff "tests/nfcast-js/cases/$1.out" "$out.out" | head -10
    head -5 "$out.err"; return 1
  fi
}
n=0
for js in tests/nfcast-js/cases/*.js; do
  for mode in "${modes[@]}"; do
    while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.05; done
    one_case "$(basename "$js" .js)" $mode || touch "$tmp/failed" &
  done
  n=$((n + 1))
done
wait; [ -e "$tmp/failed" ] && fail=1
[ $fail = 0 ] && echo "ok   nfcast-js: $n programs equal to Node.js (plain, and with a collection at every safe point)"
if [ "${NFCAST_JS_AOT:-0}" = 1 ]; then
  # original.js runs lowered; edited.js is the same program with one function changed: that one is interpreted
  a=$("$tmp/driver" tests/nfcast-js/aot/original.js 2>&1); b=$("$tmp/driver" tests/nfcast-js/aot/edited.js 2>&1)
  if [ "$a" = "$(cat tests/nfcast-js/aot/original.out)" ] && [ "$b" = "$(cat tests/nfcast-js/aot/edited.out)" ]; then
    x=$(NFCAST_JS_AOT_STATS=1 "$tmp/driver" tests/nfcast-js/aot/original.js 2>&1 >/dev/null | awk '{print $2}')
    y=$(NFCAST_JS_AOT_STATS=1 "$tmp/driver" tests/nfcast-js/aot/edited.js 2>&1 >/dev/null | awk '{print $2}')
    if [ "$y" -eq $((x - 1)) ]; then echo "ok   nfcast-js aot: $x functions of a program and the built-ins lowered; one fewer when one is edited"
    else echo "FAIL nfcast-js aot: $x functions lowered, $y when one is edited"; fail=1; fi
  else
    echo "FAIL nfcast-js aot (original.js or edited.js)"; diff tests/nfcast-js/aot/original.out <(echo "$a") | head; diff tests/nfcast-js/aot/edited.out <(echo "$b") | head; fail=1
  fi
fi
if [ "${NFCAST_JS_AOT:-0}" = 1 ]; then  # random functions: lowered, and with entries passed by, against the evaluator
  bad=0
  for js in "$tmp"/fuzz*.js; do
    NFCAST_JS_AOT_OFF=1 "$tmp/driver" "$js" > "$js.ref" 2>&1
    for stress in 0 1 2; do
      NFCAST_JS_AOT_STRESS=$stress "$tmp/driver" "$js" > "$js.out" 2>&1
      cmp -s "$js.ref" "$js.out" || { echo "FAIL nfcast-js aot $(basename "$js") (aot stress $stress)"; diff "$js.ref" "$js.out" | head -6; bad=1; }
    done
  done
  if [ $bad = 0 ]; then echo "ok   nfcast-js aot: $(cat "$tmp"/fuzz*.js.ref | wc -l) results of random functions equal to the evaluator's"; else fail=1; fi
fi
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
  for name in after_reference elements realms shadow_realm temporal temporal_calendars date_local; do
    tz=UTC; [ $name = date_local ] && tz=EST5EDT,M3.2.0,M11.1.0  # a rule of its own: needs no time zone database
    if ! (cd tests/nfcast-js/newer && TZ=$tz NFCAST_JS_GC_STRESS=$stress "$tmp/driver" "$name.js" > "$tmp/newer.$name.$stress.out" 2> "$tmp/newer.$name.$stress.err") ||
       ! cmp -s "$tmp/newer.$name.$stress.out" "tests/nfcast-js/newer/$name.out"; then
      echo "FAIL nfcast-js newer/$name (gc stress $stress)"; diff "tests/nfcast-js/newer/$name.out" "$tmp/newer.$name.$stress.out" | head -10
      head -5 "$tmp/newer.$name.$stress.err"; fail=1
    else
      echo "ok   nfcast-js newer/$name (gc stress $stress)"
    fi
  done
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
