#!/usr/bin/env bash
# nfcast-py, the Python-subset interpreter in lib/ast/py (docs/notes/nfcast-py.md), built with the host C++ compiler ($CXX,
# default c++; the engine is plain C++17):
#   - driver.cpp runs every tests/nfcast-py/cases/*.py; its stdout must equal the .out next to it, which CPython 3.14 wrote
#     (tests/nfcast-py/regen.sh). Each program runs twice: as is, and collecting at every safe point (NFCAST_PY_GC_STRESS=1),
#     which must not change the output (finalization order included); and a third time from a bytecode image
#     (State::compile_to_bytes, then exec_bytes in another State)
#   - host.cpp checks the host API: a native that suspends the running Python (in a loop, a nested call, a generator, a
#     try/finally, a key function), resume / throw_into / abandon, suspension refused in a nested call, host objects,
#     walking the globals, pinned values; plain and with forced collection
#   NFCAST_PY_SANITIZE=1   builds with -fsanitize=address,undefined
#   NFCAST_PY_FLAGS="..."  extra compiler flags, e.g. -m32 (32-bit pointers and size_t; Python ints stay 64-bit)
#   NFCAST_PY_RUN=node NFCAST_PY_EXE=.js   run the programs through a runner (run_wasm.sh sets these for emscripten)
cd "$(dirname "$0")/../.."
CXX=${CXX:-c++}
flags=(-std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -I lib/ast/py)
read -ra extra <<< "${NFCAST_PY_FLAGS:-}"; flags+=("${extra[@]}")
[ "${NFCAST_PY_SANITIZE:-0}" = 1 ] && flags+=(-O1 -fsanitize=address,undefined -fno-omit-frame-pointer)
read -ra runner <<< "${NFCAST_PY_RUN:-}"; exe=${NFCAST_PY_EXE:-}
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
. tests/ast/jobs.sh
objs=()
jobs=$(nproc 2>/dev/null || echo 4); [ "$jobs" -gt 4 ] && jobs=4
for f in lib/ast/py/*.cpp tests/nfcast-py/driver.cpp tests/nfcast-py/host.cpp; do
  o=$tmp/$(basename "$f" .cpp).o; objs+=("$o")
  while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.05; done
  job "$o" "$CXX" "${flags[@]}" -c "$f" -o "$o"
done
jobs_ok "${objs[@]}" || fail=1
if [ $fail = 1 ]; then echo "FAIL nfcast-py (build)"; cat "$tmp"/*.log | head -40; exit 1; fi
engine=(); for o in "${objs[@]}"; do case $(basename "$o") in driver.o|host.o) ;; *) engine+=("$o") ;; esac; done
"$CXX" "${flags[@]}" "${engine[@]}" "$tmp/driver.o" -o "$tmp/driver$exe" && "$CXX" "${flags[@]}" "${engine[@]}" "$tmp/host.o" -o "$tmp/host$exe" ||
  { echo "FAIL nfcast-py (link)"; exit 1; }
n=0
for py in tests/nfcast-py/cases/*.py; do
  name=$(basename "$py" .py)
  for stress in 0 1 bytes; do
    opt=(); [ $stress = bytes ] && opt=(--bytes)
    if ! (cd tests/nfcast-py/cases && NFCAST_PY_GC_STRESS=${stress/bytes/0} "${runner[@]}" "$tmp/driver$exe" "${opt[@]}" "$name.py" > "$tmp/$name.$stress.out" 2> "$tmp/$name.$stress.err") ||
       ! cmp -s "$tmp/$name.$stress.out" "tests/nfcast-py/cases/$name.out"; then
      echo "FAIL nfcast-py case $name ($stress)"; diff "tests/nfcast-py/cases/$name.out" "$tmp/$name.$stress.out" | head -10
      head -5 "$tmp/$name.$stress.err"; fail=1
    fi
  done
  n=$((n + 1))
done
[ $fail = 0 ] && echo "ok   nfcast-py: $n programs equal to CPython 3.14 (plain, with a collection at every safe point, and from bytecode images)"
# Precompiled tier: tools/nfcast-py-compile writes an image at build time; the driver runs it with --image.
"$CXX" "${flags[@]}" "${engine[@]}" tools/nfcast-py-compile/nfcast_py_compile.cpp -o "$tmp/nfcast-py-compile$exe" &&
  "$tmp/nfcast-py-compile$exe" tests/nfcast-py/cases/quickening.py -o "$tmp/quickening.nfpyc" &&
  (cd tests/nfcast-py/cases && "${runner[@]}" "$tmp/driver$exe" --image "$tmp/quickening.nfpyc" > "$tmp/quickening.image.out" 2> "$tmp/quickening.image.err") &&
  cmp -s "$tmp/quickening.image.out" tests/nfcast-py/cases/quickening.out &&
  echo "ok   nfcast-py precompiled image (tools/nfcast-py-compile + driver --image)" || { echo "FAIL nfcast-py precompiled image"; head -5 "$tmp/quickening.image.err"; fail=1; }
# Hot-code lowering: tools/nfcast-py-lower generates C++ for tests/nfcast-py/hot.py; lower_test runs the
# generated entry points and checks them against the interpreter.
"$CXX" "${flags[@]}" "${engine[@]}" tools/nfcast-py-lower/nfcast_py_lower.cpp -o "$tmp/nfcast-py-lower$exe" &&
  "$tmp/nfcast-py-lower$exe" tests/nfcast-py/hot.py -o "$tmp/hot.cpp" &&
  "$CXX" "${flags[@]}" "${engine[@]}" tests/nfcast-py/lower_test.cpp "$tmp/hot.cpp" -o "$tmp/lower_test$exe" &&
  "${runner[@]}" "$tmp/lower_test$exe" tests/nfcast-py/hot.py &&
  echo "ok   nfcast-py hot-code lowering (tools/nfcast-py-lower)" || { echo "FAIL nfcast-py hot-code lowering"; fail=1; }
for stress in 0 1; do
  if NFCAST_PY_GC_STRESS=$stress "${runner[@]}" "$tmp/host$exe" > "$tmp/host.$stress.out" 2>&1; then
    echo "ok   nfcast-py host (gc stress $stress): $(tail -1 "$tmp/host.$stress.out")"
  else
    echo "FAIL nfcast-py host (gc stress $stress)"; head -30 "$tmp/host.$stress.out"; fail=1
  fi
done
exit $fail
