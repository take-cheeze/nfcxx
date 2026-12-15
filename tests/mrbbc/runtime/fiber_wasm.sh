#!/usr/bin/env bash
# The fibers under Emscripten (fiber_test.c, as fiber_arm.sh runs it on Arm): the JSPI switch (mrbrt_jspi.js, run by node
# with --experimental-wasm-jspi) and the Asyncify one, in each value layout, with and without a collection at every
# allocation. Skipped without emcc and node.
# Naraku is built for wasm's exceptions and longjmp here (its own directory: setup-mrbbc-wasm.rb builds the other kind).
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
rt=$root/tests/mrbbc/runtime
for tool in emcc node; do
  if ! command -v "$tool" > /dev/null; then
    echo "mrbbc-fiber-wasm: skipped (needs $tool)"
    exit 77
  fi
done
work=${TMPDIR:-/tmp}/mrbbc-fiber-wasm.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
onig_out=$(MRBBC_NARAKU_HOST=wasm32-unknown-emscripten CC=emcc AR=emar RANLIB=emranlib CFLAGS="-O2 -fwasm-exceptions -sSUPPORT_LONGJMP=wasm" "$rt/naraku.sh" "$root/build/mrbbc-naraku-wasm-eh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
common=(-std=gnu99 -O2 -w -fwasm-exceptions -sSUPPORT_LONGJMP=wasm -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=4194304
        -sSTACK_OVERFLOW_CHECK=2 -sASSERTIONS=2 -I"$onig_inc")
jspi=(-DMRBBC_FIBER_JSPI=1 --js-library "$rt/mrbrt_jspi.js" --pre-js "$rt/mrbrt_jspi_pre.js" --pre-js "$rt/fiber_wasm_main.js"
      -sEXPORTED_FUNCTIONS=_main,_mrbbc_jspi_fiber_start,_mrbbc_jspi_fiber_limits,_mrbbc_jspi_root_rest,__emscripten_stack_restore)
asyncify=(-DMRBBC_FIBER_ASYNCIFY=1 -sASYNCIFY --pre-js "$rt/fiber_wasm_main.js")
fail=0
for switch in jspi asyncify; do
  for v in 4 8 16; do
    out=$work/fiber_${switch}_$v.js
    if [ "$switch" = jspi ]; then flags=("${jspi[@]}"); else flags=("${asyncify[@]}"); fi
    if ! emcc "${common[@]}" -DMRBBC_VALUE=$v "${flags[@]}" -o "$out" "$rt/fiber_test.c" "$rt/mrbrt.c" "$onig_lib" \
         > "$work/build.log" 2>&1; then
      echo "FAIL fiber_test ($switch, value $v): the build failed"
      tail -20 "$work/build.log"
      fail=1
      continue
    fi
    for th in "" 1; do
      if ! got=$(MRBBC_GC_THRESHOLD=$th node --experimental-wasm-jspi "$out" 2>&1) ||
         ! printf '%s\n' "$got" | grep -q '^fiber_test: ok$'; then
        echo "FAIL fiber_test ($switch, value $v, threshold ${th:-default}):"
        printf '%s\n' "$got" | grep -v '^(function' | tail -5
        fail=1
      fi
    done
  done
done
[ "$fail" -eq 0 ] && echo "mrbbc-fiber-wasm: fiber_test passes with the JSPI and Asyncify switches"
exit "$fail"
