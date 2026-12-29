#!/usr/bin/env bash
# InstantGS's viewer in a window on Metal (docs/notes/cuda-metal.md, "InstantGS end to end"): viewer_window.mm, a GLFW
# window with a CAMetalLayer in place of upstream's Vulkan one, is built by the system's compiler against viewer.sh's
# library of the viewer's kernel file, and its check mode draws render.py's test view 0 in the window and writes the
# drawable it presented: the mean absolute difference of the bytes from render.py's PNG is to be INSTANTGS_VIEWER_TOL
# (0.5) or less. (Measured: 0, the same bytes.)
#   INSTANTGS_WORK    a directory train.sh has built and trained in; viewer.sh is run in it first when it has not been
#   INSTANTGS_PYTHON  a Python with numpy and PIL
#   GLFW_PREFIX       (optional) where GLFW 3 is; otherwise Homebrew's
#   INSTANTGS_VIEWER_FRAMES  (optional) also draw this many frames along the training cameras and print their rate
#   INSTANTGS_WINDOW_OUT     (optional) where to build; otherwise $INSTANTGS_WORK/viewer
# Without them, off macOS, without GLFW, or where no window can be made (no GUI session): skip.
root=$(cd "$(dirname "$0")/../../../.." && pwd)
here=$root/tests/cuda/metal/instantgs
skip() { echo "SKIP: instantgs viewer window on metal: $*"; exit 0; }
[ "$(uname -s)" = Darwin ] || skip "needs macOS"
[ -d "${INSTANTGS_WORK:-}" ] || skip "set INSTANTGS_WORK to a directory train.sh built and trained in"
work=$(cd "$INSTANTGS_WORK" && pwd)
src=$work/src
py=${INSTANTGS_PYTHON:-}
[ -n "$py" ] && "$py" -c 'import numpy, PIL' 2> /dev/null || skip "set INSTANTGS_PYTHON to a Python that has numpy and PIL"
glfw=${GLFW_PREFIX:-$(brew --prefix glfw 2> /dev/null)}
[ -n "$glfw" ] && [ -e "$glfw/include/GLFW/glfw3native.h" ] && ls "$glfw"/lib/libglfw*.dylib > /dev/null 2>&1 ||
  skip "needs GLFW 3 (set GLFW_PREFIX)"
# viewer.sh's part: the kernel file's library and the loader's objects
vw=$work/viewer
if [ ! -e "$vw/libinstantgs_viewer.dylib" ] || [ ! -e "$vw/model.cpp.o" ] || [ ! -e "$vw/camera.cpp.o" ]; then
  log=$(bash "$here/viewer.sh" 2>&1)
  s=$?
  case $log in SKIP*) skip "viewer.sh: ${log#SKIP: }" ;; esac
  [ $s = 0 ] || { echo "FAIL viewer.sh"; echo "$log" | tail -n 20; exit 1; }
fi
hostobjs=()
for n in rasterizer pairs buffers; do
  o=$work/obj/instantgs_rasterizer_$n.cpp.o
  [ -e "$o" ] || skip "INSTANTGS_WORK has no build of train.sh"
  hostobjs+=("$o")
done
renders=$(ls -d "$work"/model/test/ours_*/renders 2> /dev/null | sort -V | tail -n 1)
png=$(ls "$renders"/*.png 2> /dev/null | head -n 1)
[ -n "$png" ] || skip "INSTANTGS_WORK has no model with render.py's test views"
out=${INSTANTGS_WINDOW_OUT:-$vw}
mkdir -p "$out"
newer() { [ ! -e "$2" ] || [ "$1" -nt "$2" ]; }

# By the system's compiler, as viewer.sh's host files ("A program of two compilers")
o=$out/viewer_window.mm.o
if newer "$here/viewer_window.mm" "$o"; then
  clang++ -std=c++17 -O2 -fPIC -w -fobjc-arc -I"$here/shim" -I"$root/lib/vulkan" -I"$root/lib/metal" -I"$src/instantgs" \
    -I"$src/viewer" -I"$glfw/include" -ffp-contract=off -c "$here/viewer_window.mm" -o "$o" > "$o.log" 2>&1 ||
    { echo "FAIL viewer_window.mm does not build"; tail -n 20 "$o.log"; rm -f "$o"; exit 1; }
fi
clang++ "$vw"/model.cpp.o "$vw"/camera.cpp.o "$o" "${hostobjs[@]}" -o "$out/viewer_window" -lc++ -lc++abi \
  -L"$vw" -linstantgs_viewer -Wl,-rpath,"$vw" -L"$work/pkg" -linstantgs_kernels -Wl,-rpath,"$work/pkg" \
  -L"$root/build" -lnfcxx_cudart_mtl -Wl,-rpath,"$root/build" -L"$glfw/lib" -lglfw -Wl,-rpath,"$glfw/lib" \
  -framework Cocoa -framework Metal -framework QuartzCore -Wl,-export_dynamic > "$out/window_link.log" 2>&1 ||
  { echo "FAIL the viewer window's link"; tail -n 20 "$out/window_link.log"; exit 1; }
echo "ok   InstantGS's viewer window builds for Metal"

# render.py's test view k is cameras.json's entry k
k=$(basename "$png" .png)
"$out/viewer_window" -m "$work/model" --camera "$((10#$k))" --frames 3 --dump "$out/window_$k.ppm" > "$out/window_$k.log" 2>&1
s=$?
[ $s = 77 ] && skip "no window: $(grep -a 'viewer_window:' "$out/window_$k.log" | tail -n 1)"
if [ $s != 0 ]; then
  echo "FAIL the viewer window's view $k: status $s"; tail -n 20 "$out/window_$k.log"; exit 1
fi
"$py" - "$out/window_$k.ppm" "$png" "${INSTANTGS_VIEWER_TOL:-0.5}" "$k" << 'EOF' || exit 1
import sys
import numpy
from PIL import Image
a, b = (numpy.asarray(Image.open(p).convert("RGB")).astype(numpy.int32) for p in sys.argv[1:3])
if a.shape != b.shape:
    print(f"FAIL the viewer window's view {sys.argv[4]} is {a.shape[1]}x{a.shape[0]} and render.py's {b.shape[1]}x{b.shape[0]}")
    sys.exit(1)
d = numpy.abs(a - b)
ok = d.mean() <= float(sys.argv[3]) and a.max() > 0
print(f"{'ok  ' if ok else 'FAIL'} the viewer window's view {sys.argv[4]} against render.py's: mean difference {d.mean():.4f}, largest {d.max()}")
sys.exit(not ok)
EOF
if [ -n "${INSTANTGS_VIEWER_FRAMES:-}" ]; then
  "$out/viewer_window" -m "$work/model" --follow --frames "$INSTANTGS_VIEWER_FRAMES" > "$out/window_frames.log" 2>&1 ||
    { echo "FAIL the viewer window's frames"; tail -n 20 "$out/window_frames.log"; exit 1; }
  grep -a 'fps' "$out/window_frames.log"
fi
echo "ok   InstantGS's viewer window draws on Metal"
