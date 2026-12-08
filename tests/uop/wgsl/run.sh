#!/usr/bin/env bash
# WGSL rendering (lib/uop/nfcuop_wgsl.hpp): the golden text and the refusals (tests/uop/test_wgsl.cpp), then every case
# module runs on WebGPU and is compared with the interpreter (runner.js). The WebGPU run uses the first of:
#   deno          Deno's WebGPU (wgpu: Vulkan, GL or Metal): run_deno.js. On Linux the system Vulkan loader is put on
#                 LD_LIBRARY_PATH, since a Nix-built deno does not find it; VK_ICD_FILENAMES picks a driver (lavapipe runs
#                 without a GPU).
#   Playwright    Chromium's WebGPU, SwiftShader without a GPU: run_playwright.cjs, when node finds playwright
#                 (NFCXX_PLAYWRIGHT, NFCXX_CHROMIUM as for tests/sycl). This is the CI path.
#   Chrome        run.html in headless Chrome (macOS: over Metal; set CHROME to another path).
# UOP_WGSL_RUNNER=deno|playwright|chrome forces one. Without any, the run is skipped and only the C++ checks run, unless
# UOP_WGSL_REQUIRE=1, which makes the skip a failure.
set -euo pipefail
cd "$(dirname "$0")/../../.."
b=$(mktemp -d); trap 'rm -rf "$b"' EXIT

L=(lib/uop/nfcuop.cpp lib/uop/nfcuop_pattern.cpp lib/uop/nfcuop_symbolic.cpp lib/uop/nfcuop_ut.cpp lib/uop/nfcuop_sym_expr.cpp lib/uop/nfcuop_shaping.cpp lib/uop/nfcuop_hir.cpp lib/uop/nfcuop_lower.cpp lib/uop/nfcuop_np.cpp lib/uop/nfcuop_arena.cpp lib/uop/nfcuop_cgen.cpp lib/uop/nfcuop_onnx_import.cpp lib/uop/nfcuop_onnxgrad.cpp lib/uop/nfcuop_ort.cpp lib/uop/nfcuop_tinygrad.cpp lib/uop/nfcuop_wgsl.cpp)
c++ -std=c++17 -O1 -Ilib/uop "${L[@]}" tests/uop/test_wgsl.cpp -o "$b/test_wgsl" 2>/dev/null
"$b/test_wgsl" "$b"

cases=("$b"/case_*.js)
runner=${UOP_WGSL_RUNNER:-}
if [ -z "$runner" ]; then
  if command -v deno >/dev/null; then runner=deno
  elif command -v node >/dev/null && node tests/uop/wgsl/run_playwright.cjs --probe >/dev/null 2>&1; then runner=playwright
  else runner=chrome
  fi
fi

case $runner in
  deno)
    vk=$(ldconfig -p 2>/dev/null | sed -n 's/.*libvulkan\.so\.1 .*=> \(.*\)/\1/p' | head -1)
    LD_LIBRARY_PATH=${vk:+$(dirname "$vk"):}${LD_LIBRARY_PATH:-} \
      deno run --unstable-webgpu --allow-read --allow-env tests/uop/wgsl/run_deno.js "${cases[@]}" 2> "$b/deno.err"
    exit $?
    ;;
  playwright)
    node tests/uop/wgsl/run_playwright.cjs "${cases[@]}"
    exit $?
    ;;
esac

chrome=${CHROME:-"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"}
if [ ! -x "$chrome" ]; then
  echo "SKIP uop/wgsl WebGPU run: no deno, no Playwright Chromium, and no Chrome at \"$chrome\" (set CHROME)"
  [ "${UOP_WGSL_REQUIRE:-0}" = 1 ] && exit 1
  exit 0
fi
# On macOS Chrome's WebGPU runs over Metal; elsewhere the flag is left to the browser's default.
flags=(--headless=new --no-sandbox --enable-unsafe-webgpu --enable-features=WebGPU --virtual-time-budget=20000)
[ "$(uname -s)" = Darwin ] && flags+=(--use-angle=metal)

fail=0
cp tests/uop/wgsl/run.html tests/uop/wgsl/runner.js "$b/"
for f in "${cases[@]}"; do
  c=$(basename "$f" .js)
  cp "$f" "$b/case.js"
  # The GPU readback can outlast the virtual time budget, and the DOM is then still "pending": retry that, not a FAIL.
  for try in 1 2 3; do
    res=$("$chrome" "${flags[@]}" --dump-dom "file://$b/run.html" 2>/dev/null | sed -n 's/.*<pre id="result">\([^<]*\)<\/pre>.*/\1/p')
    [ "$res" != pending ] && break
  done
  if [[ "$res" == PASS* ]]; then echo "ok   uop/wgsl $c on WebGPU: $res"
  else echo "FAIL uop/wgsl $c on WebGPU: ${res:-no result}"; fail=1; fi
done
exit $fail
