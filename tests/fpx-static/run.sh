#!/usr/bin/env bash
# Regression for tools/fpx-static (arXiv:2612.06994), docs/notes/fpx-static.md. Exits nonzero on failure.
#   1. check.py: Table I, the formulas against exact enumeration, Fig. 2 / Table II, SASS parsing
#      and the FPX/ILA/DFG decisions (Python 3 only).
#   2. The Z3 proofs of Section III-E, when python3 can import z3 (PYTHON=... to pick one).
#   3. With CUDA (CUDA_HOME, default /usr/local/cuda) and a GPU: MUFU on subnormal operands,
#      and the decisions on exceptions.cu's SASS.
#   4. FPX_RUN_DETECTOR=1, with build/fpx/detector/fpx_detector.so (detector/build.sh): the
#      exceptions found under the detector (LD_PRELOAD) with all, ILA's and DFG's checks.
cd "$(dirname "$0")/../.." || exit 1
root=$PWD
PYTHON=${PYTHON:-python3}
CUDA_HOME=${CUDA_HOME:-/usr/local/cuda}
export CUDA_HOME
export PATH=$CUDA_HOME/bin:$PATH  # NVBit runs cuobjdump and nvdisasm
fail=0
work=$(mktemp -d "${TMPDIR:-/tmp}/fpx-static.XXXXXX")
trap 'rm -rf "$work"' EXIT

$PYTHON tests/fpx-static/check.py || fail=1

if $PYTHON -c "import z3" 2>/dev/null; then
  (cd tools/fpx-static && $PYTHON -m fpxstatic.verify_z3) >"$work/z3.txt" || { cat "$work/z3.txt"; fail=1; }
  # Every claim proved except MUFU.RCP's infinities (subnormal x: 1/x overflows), as in the paper.
  if [ "$(grep -c 'proved (RNE RTZ RTP RTN)' "$work/z3.txt")" != 13 ] ||
     [ "$(grep -c 'MUFU.RCP  [+-]inf  FAILS' "$work/z3.txt")" != 2 ]; then
    echo "FAIL: z3 claims"; cat "$work/z3.txt"; fail=1
  else
    echo "z3: 13 claims proved in all rounding modes, MUFU.RCP inf fails as expected"
  fi
else
  echo "skip z3 (no z3 module for $PYTHON)"
fi

if [ -x "$CUDA_HOME/bin/nvcc" ] && nvidia-smi >/dev/null 2>&1; then
  sm=$(nvidia-smi --query-gpu=compute_cap --format=csv,noheader | head -1 | tr -d .)
  nvcc="$CUDA_HOME/bin/nvcc -arch=sm_$sm -lineinfo -O3"
  $nvcc -o "$work/mufu" tests/fpx-static/mufu_subnormal.cu && "$work/mufu" >"$work/mufu.txt" || fail=1
  if ! grep -q 'nonzero finite inputs giving inf: [1-9]' "$work/mufu.txt"; then
    echo "FAIL: expected MUFU to flush subnormals"; cat "$work/mufu.txt"; fail=1
  else
    echo "mufu: $(tail -1 "$work/mufu.txt") (MUFU flushes subnormal operands)"
  fi
  $nvcc -o "$work/exceptions" tests/fpx-static/exceptions.cu || fail=1
  for m in ila dfg; do
    (cd tools/fpx-static && $PYTHON -m fpxstatic analyze "$work/exceptions" --mode $m -o "$work/$m.tsv" 2>/dev/null)
  done
  (cd tools/fpx-static && $PYTHON -m fpxstatic analyze --mufu-ftz "$work/exceptions" --mode ila -o "$work/ila-ftz.tsv" 2>/dev/null)
  # mask by class: RCP DIV0 only, FMUL NaN|INF, FADD NaN (ILA) or NaN|INF (DIV fed by FMULs),
  # RSQ NaN|DIV0 (no INF: the gap), and with --mufu-ftz RSQ NaN|INF|DIV0.
  got=$(awk -F'\t' '!/^#/ {printf "%s=%s ", $4, $3}' "$work/ila.tsv")
  [ "$got" = "MUFU.RCP=4 FMUL=3 FMUL=3 FADD=1 MUFU.RSQ=5 " ] || { echo "FAIL: ila decisions: $got"; fail=1; }
  got=$(awk -F'\t' '!/^#/ {printf "%s=%s ", $4, $3}' "$work/dfg.tsv")
  [ "$got" = "MUFU.RCP=4 FMUL=3 FMUL=3 FADD=3 MUFU.RSQ=5 " ] || { echo "FAIL: dfg decisions: $got"; fail=1; }
  got=$(awk -F'\t' '!/^#/ && $4 == "MUFU.RSQ" {print $3}' "$work/ila-ftz.tsv")
  [ "$got" = 7 ] || { echo "FAIL: ila --mufu-ftz RSQ mask $got"; fail=1; }
  echo "exceptions.cu: decisions ok"

  det=$root/build/fpx/detector/fpx_detector.so
  if [ "${FPX_RUN_DETECTOR:-0}" = 1 ] && [ -f "$det" ]; then
    run() { # mode, flags file or "", expected kinds@class...
      local mode=$1 flags=$2; shift 2
      FPX_FLAGS=$flags FPX_REPORT="$work/$mode.rep" LD_PRELOAD=$det "$work/exceptions" >"$work/$mode.out" 2>&1
      got=$(awk -F'\t' '!/^#/ {split($6, s, " "); print $1 "@" s[1]}' "$work/$mode.rep" | sort | tr '\n' ' ')
      want=$(printf '%s\n' "$@" | sort | tr '\n' ' ')
      if [ "$got" = "$want" ]; then echo "detector $mode: $got"; else
        echo "FAIL: detector $mode found: $got wanted: $want"; cat "$work/$mode.out"; fail=1; fi
    }
    run fpx "" DIV0@MUFU.RCP INF@MUFU.RCP INF@FMUL INF@FMUL NaN@FADD INF@MUFU.RSQ
    run ila "$work/ila.tsv" DIV0@MUFU.RCP INF@FMUL INF@FMUL NaN@FADD
    run dfg "$work/dfg.tsv" DIV0@MUFU.RCP INF@FMUL INF@FMUL NaN@FADD
    run ila-ftz "$work/ila-ftz.tsv" DIV0@MUFU.RCP INF@MUFU.RCP INF@FMUL INF@FMUL NaN@FADD INF@MUFU.RSQ
  else
    echo "skip detector runs (FPX_RUN_DETECTOR=1 and tools/fpx-static/detector/build.sh)"
  fi
else
  echo "skip GPU checks (no $CUDA_HOME/bin/nvcc or no GPU)"
fi

[ $fail = 0 ] && echo "fpx-static: all passed"
exit $fail
