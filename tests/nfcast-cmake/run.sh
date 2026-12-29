#!/usr/bin/env bash
# nfcast-cmake, the CMake-language interpreter in lib/ast/cmake (docs/notes/nfcast-cmake.md), built with the host C++ (with nfcpoly.cpp for string(JSON))
# compiler ($CXX, default c++; the engine is plain C++17):
#   - driver.cpp configures every tests/nfcast-cmake/cases/*/CMakeLists.txt; what it prints on stderr must equal the
#     expected.txt next to it, which CMake wrote (tests/nfcast-cmake/regen.sh)
#   - host.cpp checks the tasks and the host API: async/await, what an async task sees of the layered variables,
#     execute_process running while other tasks go on, host commands that suspend, live variables, call(), properties and
#     the cache shared between tasks, deep recursion
#   generate/*/ projects: the driver writes build.ninja, ninja builds it, and the program and the generated file must
#     print what expected.txt says; with install-expected.txt, the install targets must install the files CMake did
#     (skipped without ninja)
#   cli.sh: the command line (tools/cmake), built from the same objects (skipped without ninja)
#   NFCAST_CMAKE_SANITIZE=1   builds with -fsanitize=address,undefined
#   NFCAST_CMAKE_FLAGS="..."  extra compiler flags, e.g. -m32
cd "$(dirname "$0")/../.."
CXX=${CXX:-c++}
flags=(-std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -I lib/ast/cmake)
read -ra extra <<< "${NFCAST_CMAKE_FLAGS:-}"; flags+=("${extra[@]}")
[ "${NFCAST_CMAKE_SANITIZE:-0}" = 1 ] && flags+=(-O1 -fsanitize=address,undefined -fno-omit-frame-pointer)
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
norm() { sed -E 's#\[/([^]]*/)?([^]/]*)\]#[\2]#g' "$1"; }
objs=(); pids=()
for f in lib/ast/cmake/*.cpp lib/poly/nfcpoly.cpp tests/nfcast-cmake/driver.cpp tests/nfcast-cmake/host.cpp tools/cmake/main.cpp tools/cmake/ctest.cpp tools/cmake/presets.cpp; do
  o=$tmp/$(basename "$f" .cpp).o; objs+=("$o")
  ("$CXX" "${flags[@]}" -c "$f" -o "$o" > "$o.log" 2>&1 || touch "$o.failed") & pids+=($!)
done
wait
if ls "$tmp"/*.failed > /dev/null 2>&1; then echo "FAIL nfcast-cmake (build)"; cat "$tmp"/*.log | head -40; exit 1; fi
engine=(); for o in "${objs[@]}"; do case $(basename "$o") in driver.o|host.o|main.o|ctest.o) ;; *) engine+=("$o") ;; esac; done
"$CXX" "${flags[@]}" "${engine[@]}" "$tmp/driver.o" -o "$tmp/driver" && "$CXX" "${flags[@]}" "${engine[@]}" "$tmp/host.o" -o "$tmp/host" &&
  "$CXX" "${flags[@]}" "${engine[@]}" "$tmp/main.o" "$tmp/ctest.o" -pthread -o "$tmp/nfcmake" && ln -s nfcmake "$tmp/nfctest" ||
  { echo "FAIL nfcast-cmake (link)"; exit 1; }
n=0
for d in tests/nfcast-cmake/cases/*/; do
  name=$(basename "$d")
  "$tmp/driver" "${d%/}" "$tmp/bin-$name" > /dev/null 2> "$tmp/$name.err"
  # the directory of a found file or header is the multiarch dir of the build (x86_64 or i386 under -m32): compare the names
  norm "$tmp/$name.err" > "$tmp/$name.norm"; norm "$d/expected.txt" > "$tmp/$name.expected"
  if ! cmp -s "$tmp/$name.norm" "$tmp/$name.expected"; then
    echo "FAIL nfcast-cmake case $name"; diff "$tmp/$name.expected" "$tmp/$name.norm" | head -20; fail=1
  fi
  n=$((n + 1))
done
[ $fail = 0 ] && echo "ok   nfcast-cmake: $n projects print what CMake printed"
if (cd "$tmp" && ./host > host.out 2>&1); then
  echo "ok   nfcast-cmake host: $(tail -1 "$tmp/host.out")"
else
  echo "FAIL nfcast-cmake host"; head -40 "$tmp/host.out"; fail=1
fi
if command -v ninja > /dev/null 2>&1; then
  g=0
  for d in tests/nfcast-cmake/generate/*/; do
    name=$(basename "$d"); bin=$tmp/gen-$name
    if ! "$tmp/driver" "${d%/}" "$bin" > /dev/null 2> "$tmp/gen-$name.err"; then
      echo "FAIL nfcast-cmake generate $name"; cat "$tmp/gen-$name.err"; fail=1; continue
    fi
    if ! ninja -C "$bin" all > "$tmp/gen-$name.ninja" 2>&1; then
      echo "FAIL nfcast-cmake generate $name (ninja)"; tail -20 "$tmp/gen-$name.ninja"; fail=1; continue
    fi
    { "$bin/app"; cat "$bin/gen.txt" 2>/dev/null; } > "$tmp/gen-$name.out" 2>&1
    if ! cmp -s "$tmp/gen-$name.out" "$d/expected.txt"; then
      echo "FAIL nfcast-cmake generate $name"; diff "$d/expected.txt" "$tmp/gen-$name.out" | head -20; fail=1
    fi
    if [ -f "$d/install-expected.txt" ]; then
      # install: the install target into one staging directory, then the component target into another; the files and
      # their permissions must be what CMake installed (install-expected.txt)
      { echo "== install"; stage=$tmp/stage-$name
        DESTDIR=$stage ninja -C "$bin" install > "$tmp/gen-$name.install" 2>&1 || { echo "FAIL nfcast-cmake generate $name (install)"; tail -20 "$tmp/gen-$name.install"; fail=1; continue; }
        (cd "$stage" && find . -type f -exec stat -c '%a %n' {} + | sort -k2)
        echo "== install/tools"; stage=$tmp/stage2-$name
        DESTDIR=$stage ninja -C "$bin" install/tools > "$tmp/gen-$name.install2" 2>&1 || { echo "FAIL nfcast-cmake generate $name (install/tools)"; fail=1; continue; }
        (cd "$stage" && find . -type f -exec stat -c '%a %n' {} + | sort -k2); } > "$tmp/gen-$name.inst"
      if ! cmp -s "$tmp/gen-$name.inst" "$d/install-expected.txt"; then
        echo "FAIL nfcast-cmake generate $name (install)"; diff "$d/install-expected.txt" "$tmp/gen-$name.inst" | head -20; fail=1; continue
      fi
    fi
    g=$((g + 1))
  done
  [ $fail = 0 ] && echo "ok   nfcast-cmake generate: $g projects build with ninja and run as expected, install included"
  bash tests/nfcast-cmake/cli.sh "$tmp/nfcmake" || fail=1
else
  echo "skip nfcast-cmake generate: ninja is not installed"
fi
exit $fail
