#!/usr/bin/env bash
# ffmpeg and OpenCV filters as ONNX (lean/Vision).
#
# Lean's kernel checks the proofs. The answers to cases.txt are computed by Lean's own build of the compiler (vision_onnx)
# and by nfcxx's (LeanPathB -> lean_lower -> QBE, as a library), and must agree. Then check.rb compares what the models
# compute with ffmpeg and with OpenCV, pixel by pixel, where those and onnxruntime are installed, and custom.rb the
# operators of the custom domains with them. ORT_INCLUDE=DIR (tools/vision-ops/build.sh) adds their kernels.
# The Ruby front end is scripts/uopgen/vision; the tests reach ONNX Runtime and OpenCV through peer.py.
# front.rb compares the models of ffmpeg commands (scaling and pixel formats too) and of traced OpenCV functions with those programs, and the code that
# scripts/uopgen/targets/host_image.rb makes of the models with ONNX Runtime. video.rb compares whole commands, with files (scripts/uopgen/vision/run.rb),
# frames.rb the filters over time on short videos, and gst.rb pipelines with the GStreamer element of tools/vision-gst, where GStreamer and its headers are installed.
#
# Exit 77 (skip) when lean, lake, ruby, or a code generator is not available.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
qbe=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")}
if ! command -v lean >/dev/null 2>&1 || ! command -v lake >/dev/null 2>&1 || ! command -v ruby >/dev/null 2>&1 ||
   [ -z "$qbe" ] || [ ! -x "$qbe" ]; then
  echo "SKIP tests/lean-pathb/vision: need lean, lake, ruby, and a code generator (scripts/pathb-cg.rb, or QBE=path)"
  exit 77
fi
(cd "$root/lean" && lake build Vision LeanPathB vision_onnx >/dev/null) || { echo "FAIL: lake build"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/lean-pathb-vision-XXXXXX")
trap 'rm -rf "$work"' EXIT
fail=0

# The comparisons run beside the build below.
pids=()
if python3 -c "import onnxruntime, numpy" 2>/dev/null; then
  if [ -n "${ORT_INCLUDE:-}" ]; then
    if sh "$root/tools/vision-ops/build.sh" "$work/vision_ops.so" > "$work/log" 2>&1; then export VISION_OPS="$work/vision_ops.so"
    else tail -n 20 "$work/log"; echo "FAIL: building tools/vision-ops"; fail=1; fi
  fi
  if command -v gst-launch-1.0 >/dev/null && pkg-config gstreamer-video-1.0 2>/dev/null; then
    mkdir "$work/gst"
    if sh "$root/tools/vision-gst/build.sh" "$work/gst/libgstvisionfilter.so" > "$work/log" 2>&1; then
      VISION_GST="$work/gst" ruby "$here/gst.rb" > "$work/pipelines" 2>&1 & pids+=("$!:pipelines")
    else tail -n 20 "$work/log"; echo "FAIL: building tools/vision-gst"; fail=1; fi
  else
    echo "skipped: gst (needs gst-launch-1.0 and libgstreamer-plugins-base1.0-dev)"
  fi
  ruby "$here/custom.rb" > "$work/custom" 2>&1 & pids+=("$!:custom")
  ruby "$here/front.rb" code > "$work/code" 2>&1 & pids+=("$!:code")
else
  echo "skipped: custom (needs onnxruntime and numpy for peer.py)"
fi
for part in ffmpeg opencv; do
  module=numpy; [ "$part" = opencv ] && module=cv2
  if python3 -c "import onnxruntime, $module" 2>/dev/null && { [ "$part" = opencv ] || command -v "${FFMPEG:-ffmpeg}" >/dev/null; }; then
    ruby "$here/check.rb" "$part" > "$work/$part" 2>&1 & pids+=("$!:$part")
    front=opencv; [ "$part" = ffmpeg ] && front=commands
    if [ "$part" = ffmpeg ]; then
      ruby "$here/video.rb" > "$work/video" 2>&1 & pids+=("$!:video")
      ruby "$here/frames.rb" > "$work/frames" 2>&1 & pids+=("$!:frames")
    fi
    ruby "$here/front.rb" "$front" > "$work/front-$part" 2>&1 & pids+=("$!:front-$part")
  else
    echo "skipped: $part (needs onnxruntime and $part for peer.py)"
  fi
done

{ echo "import Vision"; for t in lower_correct fuse_correct compile_correct calls_correct; do echo "#print axioms Nfcxx.Vision.$t"; done; } > "$work/Axioms.lean"
if ! (cd "$root/lean" && lake env lean "$work/Axioms.lean") > "$work/axioms" 2>&1 ||
   sed 's/propext\|Classical.choice\|Quot.sound//g' "$work/axioms" |
     grep -v 'depends on axioms: \[[, ]*\]$\|does not depend on any axioms$'; then
  cat "$work/axioms"; echo "FAIL: the theorems need more than Lean's own axioms"; fail=1
fi

mapfile -t requests < "$here/cases.txt"
for r in "${requests[@]}"; do
  IFS=/ read -r -a args <<< "$r"
  "$root/lean/.lake/build/bin/vision_onnx" "${args[@]}"
done > "$work/want"
# Lean's build against answers written down (as in tests/lean-pathb/arith/run.sh): a wrong edit of Vision/Text.lean
# changes Lean's build and nfcxx's alike. After a change that is meant: cp the file this names over cases.want.
if ! cmp -s "$work/want" "$here/cases.want"; then
  diff "$here/cases.want" "$work/want" | head -n 12
  cp "$work/want" "${TMPDIR:-/tmp}/vision-cases.want"
  echo "FAIL: Lean's build answers differently from cases.want (the answers now: ${TMPDIR:-/tmp}/vision-cases.want)"; fail=1
fi

export LEANPATHB_SKIP_LAKE=1 LEANPATHB_GMP=0 QBE="$qbe"
printf 'import Vision\n' > "$work/Entry.lean"
if ! bash "$root/scripts/lean-pathb-run.sh" -l "$work/vision.so" "$work/Entry.lean" Nfcxx.Vision.answer > "$work/log" 2>&1 ||
   ! cc -O1 -I"$root/tests/lean-pathb/runtime" -o "$work/host" "$here/../arith/host.c" "$work/vision.so" -Wl,-rpath,"$work" \
     >> "$work/log" 2>&1; then
  tail -n 20 "$work/log"; echo "FAIL: building the compiler with nfcxx"; fail=1
elif "$work/host" "$here/cases.txt" > "$work/got" && cmp "$work/want" "$work/got"; then
  echo "ok: ${#requests[@]} requests, nfcxx's build against Lean's"
else
  echo "FAIL: nfcxx's build differs from Lean's"; fail=1
fi

for p in "${pids[@]}"; do
  wait "${p%%:*}" || [ $? = 77 ] || { echo "FAIL: ${p#*:}"; fail=1; }
  tail -n 12 "$work/${p#*:}"
done
[ "$fail" = 0 ] && echo "PASS tests/lean-pathb/vision"
exit "$fail"
