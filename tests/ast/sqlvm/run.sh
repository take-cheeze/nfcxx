#!/usr/bin/env bash
# nfcast's SQLite bytecode machine (lib/ast/nfcast_sqlvm.*, docs/notes/ast.md, "SQLite bytecode"), per back end:
#   - scripts/setup-sqlvm.sh builds SQLite with the one-instruction copy of its interpreter, and the shim, with nfcc (cached in
#     build/sqlvm/<backend>; the first build takes minutes on Path B)
#   - tests/ast/sqlvm/sqlvm_test.cpp runs every statement of its list with sqlite3_step and on the machine; the rows, the errors and
#     (for statements that write) the tables afterwards must be the same; then the counters, a schema change, refusals. Plain and
#     with a collection at every safe point (NFCAST_GC_STRESS=1)
#   - tests/ast/sqlvm/driver.cpp runs every tests/ast/sqlvm/cases/*.lua (the `sql` library); its stdout must equal the .out next to
#     it, plain and with NFCAST_GC_STRESS=1
#   NFCXX_BACKEND=pathb|gcc|qbe   (default: pathb and gcc)
cd "$(dirname "$0")/../../.."
backends=${NFCXX_BACKEND:-"pathb gcc"}
srcs=(lib/ast/nfcast_core.cpp lib/ast/nfcast_ops.cpp lib/ast/nfcast_parse.cpp lib/ast/nfcast_nodes.cpp lib/ast/nfcast_lib.cpp
      lib/ast/nfcast_tier.cpp lib/ast/nfcast_jit.cpp lib/ast/nfcast_jitprof.cpp lib/ast/nfcast_bytecode.cpp tools/lua54bc/lua54_chunk.cpp lib/ast/nfcast_sqlvm.cpp)
unset NFCAST_TIER NFCAST_TIER_THRESHOLD NFCAST_GC_STRESS NFCAST_INLINE NFCAST_INLINE_WARM
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
for be in $backends; do
  out=$tmp/$be; mkdir -p "$out"
  if ! NFCXX_BACKEND=$be scripts/setup-sqlvm.sh > "$out/setup.log" 2>&1; then
    echo "FAIL $be sqlvm (setup-sqlvm)"; grep -v warning "$out/setup.log" | tail -20; fail=1; continue
  fi
  shim=build/sqlvm/$be/nfcast_sqlvm_shim.o
  objs=(); pids=(); bad=0
  for f in "${srcs[@]}" tests/ast/sqlvm/sqlvm_test.cpp tests/ast/sqlvm/driver.cpp; do
    o=$out/$(basename "$f" .cpp).o; objs+=("$o")
    while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.05; done
    (NFCXX_BACKEND=$be ./nfcxx -c -O2 -I lib/ast -I build/sqlvm/src "$f" -o "$o" > "$o.log" 2>&1) & pids+=($!)
  done
  for p in "${pids[@]}"; do wait "$p" || bad=1; done
  if [ $bad = 1 ]; then echo "FAIL $be sqlvm (build)"; cat "$out"/*.o.log | grep -v prelinker | head -40; fail=1; continue; fi
  lib=(); for o in "${objs[@]}"; do case $(basename "$o") in sqlvm_test.o|driver.o) ;; *) lib+=("$o") ;; esac; done
  if ! NFCXX_BACKEND=$be ./nfcxx "${lib[@]}" "$out/sqlvm_test.o" "$shim" -o "$out/sqlvm_test" -lpthread -ldl -lm > "$out/link.log" 2>&1 ||
     ! NFCXX_BACKEND=$be ./nfcxx "${lib[@]}" "$out/driver.o" "$shim" -o "$out/driver" -lpthread -ldl -lm >> "$out/link.log" 2>&1; then
    echo "FAIL $be sqlvm (link)"; head -20 "$out/link.log"; fail=1; continue
  fi
  for gc in 0 1; do
    if NFCAST_GC_STRESS=$gc "$out/sqlvm_test" > "$out/test.$gc.log" 2>&1; then
      echo "ok   $be sqlvm against sqlite3_step$([ $gc = 1 ] && echo ' (gc stress)'): $(tail -1 "$out/test.$gc.log")"
    else
      echo "FAIL $be sqlvm against sqlite3_step$([ $gc = 1 ] && echo ' (gc stress)')"; grep -v '^refused' "$out/test.$gc.log" | head -40; fail=1
    fi
  done
  n=0; bad=0
  for lua in tests/ast/sqlvm/cases/*.lua; do
    for gc in 0 1; do
      if ! NFCAST_GC_STRESS=$gc "$out/driver" "$lua" > "$out/case.out" 2> "$out/case.err" || ! cmp -s "$out/case.out" "${lua%.lua}.out"; then
        echo "FAIL $be sqlvm $(basename "$lua")$([ $gc = 1 ] && echo ' (gc stress)')"; diff "$out/case.out" "${lua%.lua}.out" | head -20; head -5 "$out/case.err"
        bad=1; fail=1
      fi
    done
    n=$((n + 1))
  done
  [ $bad = 0 ] && echo "ok   $be sqlvm scripts ($n, plain and gc stress)"
done
exit $fail
