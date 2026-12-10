#!/usr/bin/env bash
# tests/nfcast-py/run.sh built with emscripten (em++, wasm32) and run under node: the same programs and host checks.
# Extra flags in NFCAST_PY_FLAGS are passed on (e.g. -fno-exceptions -fno-rtti).
here=$(cd "$(dirname "$0")" && pwd)
command -v em++ > /dev/null || { echo "FAIL nfcast-py wasm: em++ not found (emscripten)"; exit 1; }
command -v node > /dev/null || { echo "FAIL nfcast-py wasm: node not found"; exit 1; }
# NODERAWFS reads the cases from the real file system; wasm_env.js hands the NFCAST_PY_* variables to getenv.
CXX=em++ NFCAST_PY_RUN=node NFCAST_PY_EXE=.js \
  NFCAST_PY_FLAGS="-sNODERAWFS=1 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1MB -sEXIT_RUNTIME=1 -Wno-limited-postlink-optimizations --pre-js $here/wasm_env.js ${NFCAST_PY_FLAGS:-}" \
  exec "$here/run.sh"
