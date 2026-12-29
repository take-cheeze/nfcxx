#!/usr/bin/env bash
# InstantGS's viewer draws on Metal, without its window (docs/notes/cuda-metal.md, "InstantGS end to end"): the viewer's
# kernel file (viewer/renderer.cu) is built by nfcxx as a library beside train.sh's, its loader and viewer_headless.cpp by
# the system's compiler with the rasterizer's host objects, and each test view of the trained model is drawn and compared
# with render.py's PNG of that view: the mean absolute difference of the bytes is to be INSTANTGS_VIEWER_TOL (0.5) or less.
# (Measured: 0, the two are the same bytes; a wrong view of the synthetic scene is 8 or more.)
#   INSTANTGS_WORK    a directory train.sh has built and trained in (src/, cu/, obj/, pkg/, model/)
#   INSTANTGS_PYTHON  a Python with numpy and PIL
#   INSTANTGS_VIEWER_FRAMES  (optional) draw the first view this many more times and print the mean time of one
# Without them, off macOS or without the Path B front end: skip. Nothing of train.sh's is written; the build is in
# $INSTANTGS_WORK/viewer.
root=$(cd "$(dirname "$0")/../../../.." && pwd)
here=$root/tests/cuda/metal/instantgs
skip() { echo "SKIP: instantgs viewer on metal: $*"; exit 0; }
[ "$(uname -s)" = Darwin ] || skip "needs macOS"
[ -x "$root/build/pathb/cmake/bin/cpfe" ] || skip "needs scripts/setup-pathb.sh"
[ -d "${INSTANTGS_WORK:-}" ] || skip "set INSTANTGS_WORK to a directory train.sh built and trained in"
work=$(cd "$INSTANTGS_WORK" && pwd)
src=$work/src
[ -e "$src/viewer/renderer.cu" ] && [ -e "$work/pkg/libinstantgs_kernels.dylib" ] || skip "INSTANTGS_WORK has no build of train.sh"
hostobjs=()
for n in rasterizer pairs buffers; do
  o=$work/obj/instantgs_rasterizer_$n.cpp.o
  [ -e "$o" ] || skip "INSTANTGS_WORK has no build of train.sh"
  hostobjs+=("$o")
done
renders=$(ls -d "$work"/model/test/ours_*/renders 2> /dev/null | sort -V | tail -n 1)
[ -n "$renders" ] && ls "$renders"/*.png > /dev/null 2>&1 || skip "INSTANTGS_WORK has no model with render.py's test views"
py=${INSTANTGS_PYTHON:-}
[ -n "$py" ] && "$py" -c 'import numpy, PIL' 2> /dev/null || skip "set INSTANTGS_PYTHON to a Python that has numpy and PIL"
out=$work/viewer
mkdir -p "$out"
export TMPDIR=$work NFCXX_CU_CACHE=$work/cache NFCXX_CUDA_TARGET=metal NFCXX_BACKEND=gcc
unset CUDA_HOME
newer() { [ ! -e "$2" ] || [ "$1" -nt "$2" ]; }

# the kernel file, by nfcxx, in a library of its own that takes the trainer's kernels from train.sh's library
o=$out/renderer.cu.o
if newer "$src/viewer/renderer.cu" "$o"; then
  "$root/nfcxx" -std=c++17 -fPIC -I"$root/lib/vulkan" -I"$root/lib/cuda/host" -I"$src/instantgs" -I"$src/viewer" -c "$src/viewer/renderer.cu" \
    -o "$o" > "$o.log" 2>&1 || { echo "FAIL viewer/renderer.cu does not build"; tail -n 20 "$o.log"; rm -f "$o"; exit 1; }
fi
# the host files, by the system's compiler
host=(-std=c++17 -O2 -fPIC -w -I"$here/shim" -I"$root/lib/vulkan" -I"$root/lib/metal" -I"$src/instantgs" -I"$src/viewer" -ffp-contract=off)
for f in "$src/viewer/model.cpp" "$src/viewer/camera.cpp" "$here/viewer_headless.cpp"; do
  o=$out/$(basename "$f").o
  newer "$f" "$o" || continue
  clang++ "${host[@]}" -c "$f" -o "$o" > "$o.log" 2>&1 || { echo "FAIL $f does not build"; tail -n 20 "$o.log"; rm -f "$o"; exit 1; }
done
# Two images again ("A program of two compilers"): the renderer with nfcxx's runtime, and the program with libc++abi. The
# rasterizer's host objects are the program's own, and it exports them: both kernel libraries look them up when loaded.
rt=(-L"$root/build" -lnfcxx_cudart_mtl -Wl,-rpath,"$root/build")
kernels=(-L"$work/pkg" -linstantgs_kernels -Wl,-rpath,"$work/pkg")
"$root/nfcxx" -std=c++17 -shared -fPIC "$out/renderer.cu.o" -o "$out/libinstantgs_viewer.dylib" "${kernels[@]}" "${rt[@]}" \
  -Wl,-install_name,@rpath/libinstantgs_viewer.dylib -Wl,-undefined,dynamic_lookup > "$out/link.log" 2>&1 &&
  clang++ "$out"/model.cpp.o "$out"/camera.cpp.o "$out"/viewer_headless.cpp.o "${hostobjs[@]}" -o "$out/viewer_headless" -lc++ -lc++abi \
    -L"$out" -linstantgs_viewer -Wl,-rpath,"$out" "${kernels[@]}" "${rt[@]}" -Wl,-export_dynamic >> "$out/link.log" 2>&1 ||
  { echo "FAIL the viewer's link"; tail -n 20 "$out/link.log"; exit 1; }
echo "ok   InstantGS's viewer builds for Metal"

# render.py's test view k is cameras.json's entry k
fail=0
first=1
for png in "$renders"/*.png; do
  k=$(basename "$png" .png)
  frames=
  [ $first = 1 ] && frames=${INSTANTGS_VIEWER_FRAMES:-}
  first=0
  "$out/viewer_headless" "$work/model" "$((10#$k))" "$out/$k.ppm" $frames > "$out/$k.log" 2>&1
  s=$?
  if [ $s != 0 ]; then
    echo "FAIL the viewer's view $k: status $s"; tail -n 20 "$out/$k.log"; fail=1; continue
  fi
  grep -a 'frame time' "$out/$k.log"
  "$py" - "$out/$k.ppm" "$png" "${INSTANTGS_VIEWER_TOL:-0.5}" "$k" << 'EOF' || fail=1
import sys
import numpy
from PIL import Image
a, b = (numpy.asarray(Image.open(p).convert("RGB")).astype(numpy.int32) for p in sys.argv[1:3])
if a.shape != b.shape:
    print(f"FAIL the viewer's view {sys.argv[4]} is {a.shape[1]}x{a.shape[0]} and render.py's {b.shape[1]}x{b.shape[0]}")
    sys.exit(1)
d = numpy.abs(a - b)
ok = d.mean() <= float(sys.argv[3]) and a.max() > 0
print(f"{'ok  ' if ok else 'FAIL'} the viewer's view {sys.argv[4]} against render.py's: mean difference {d.mean():.4f}, largest {d.max()}")
sys.exit(not ok)
EOF
done
[ $fail = 0 ] || exit 1
echo "ok   InstantGS's viewer draws on Metal"
