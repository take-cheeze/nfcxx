#!/usr/bin/env bash
# InstantGS trains and renders on Metal (docs/notes/cuda-metal.md, "InstantGS end to end"): a copy with port.patch is built
# (its kernel files by nfcxx as one library, its host files by the system's compiler as the Python extension), a scene of
# synthetic_scene.py is trained for 999 steps and its test views are rendered; their PSNR is to be 30 dB or more.
#   INSTANTGS_DIR     a checkout of github.com/jonggul2/InstantGS at e2a14b9
#   INSTANTGS_PYTHON  a Python with torch 2.8 and InstantGS's own requirements
#   INSTANTGS_WORK    (optional) a directory that keeps the build between runs
#   INSTANTGS_SCENE   (optional) a COLMAP scene in place of the synthetic one; INSTANTGS_ARGS its arguments of train.py
# Without the first two, off macOS, without the Path B front end or Homebrew's jpeg-turbo and libdeflate: skip.
root=$(cd "$(dirname "$0")/../../../.." && pwd)
here=$root/tests/cuda/metal/instantgs
skip() { echo "SKIP: instantgs on metal: $*"; exit 0; }
[ "$(uname -s)" = Darwin ] || skip "needs macOS"
[ -x "$root/build/pathb/cmake/bin/cpfe" ] || skip "needs scripts/setup-pathb.sh"
[ -d "${INSTANTGS_DIR:-}/instantgs" ] || skip "set INSTANTGS_DIR to a checkout of InstantGS"
py=${INSTANTGS_PYTHON:-}
[ -n "$py" ] && "$py" -c 'import torch, numpy, PIL' 2> /dev/null || skip "set INSTANTGS_PYTHON to a Python that has torch"
jpeg=$(brew --prefix jpeg-turbo 2> /dev/null) && deflate=$(brew --prefix libdeflate 2> /dev/null) && [ -d "$jpeg/include" ] && [ -d "$deflate/include" ] ||
  skip "needs Homebrew's jpeg-turbo and libdeflate"
if [ -n "${INSTANTGS_WORK:-}" ]; then work=$INSTANTGS_WORK; mkdir -p "$work"; else work=$(mktemp -d); trap 'rm -rf "$work"' EXIT; fi
work=$(cd "$work" && pwd)
src=$work/src
if [ ! -e "$work/patched" ] || [ "$here/port.patch" -nt "$work/patched" ]; then
  rm -rf "$src" "$work/cu" "$work/obj" && mkdir -p "$src" && (cd "$INSTANTGS_DIR" && tar cf - --exclude .git .) | tar xf - -C "$src" &&
    patch -s -p1 -d "$src" < "$here/port.patch" && touch "$work/patched" || { echo "FAIL port.patch does not apply"; exit 1; }
fi
mkdir -p "$work/cu" "$work/obj" "$work/pkg"
export TMPDIR=$work NFCXX_CU_CACHE=$work/cache NFCXX_CUDA_TARGET=metal NFCXX_BACKEND=gcc
unset CUDA_HOME
jobs_max=${INSTANTGS_JOBS:-3}
newer() { [ ! -e "$2" ] || [ "$1" -nt "$2" ]; }
throttle() { while [ "$(jobs -r | wc -l)" -ge "$jobs_max" ]; do sleep 1; done; }

# the kernel files: InstantGS's own but common/radix_sort.cu, whose replacement is here, and the device-wide CUB
kernels=$(cd "$src" && find instantgs -name '*.cu' ! -path instantgs/common/radix_sort.cu | sort | sed "s|^|$src/|")
for f in $kernels "$here/radix_sort.cu" "$root/lib/cuda/cub/device.cu"; do
  o=$work/cu/$(echo "${f#"$src/"}" | tr / _).o
  newer "$f" "$o" || continue
  throttle
  ( "$root/nfcxx" -std=c++17 -fPIC -I"$root/lib/vulkan" -I"$root/lib/cuda/host" -I"$src/instantgs" -c "$f" -o "$o" > "$o.log" 2>&1 ||
      { echo "FAIL $f does not build"; tail -n 20 "$o.log"; rm -f "$o"; } ) &
done
wait
for f in $kernels; do [ -e "$work/cu/$(echo "${f#"$src/"}" | tr / _).o" ] || exit 1; done

# the host files, by the system's compiler: PyTorch's headers are its
torch=$("$py" -c 'import torch, os; print(os.path.dirname(torch.__file__))') && pyinc=$("$py" -c 'import sysconfig; print(sysconfig.get_paths()["include"])') || exit 1
host=(-std=c++17 -O2 -fPIC -w -I"$here/shim" -I"$root/lib/vulkan" -I"$root/lib/metal" -I"$src/instantgs" -I"$torch/include"
  -I"$torch/include/torch/csrc/api/include" -I"$pyinc" -DTORCH_EXTENSION_NAME=_instantgs -D__CUDA_NO_HALF_OPERATORS__
  -D__CUDA_NO_HALF_CONVERSIONS__ -D__CUDA_NO_BFLOAT16_CONVERSIONS__ -D__CUDA_NO_HALF2_OPERATORS__ -ffp-contract=off)
sources=$(cd "$src" && find instantgs -name '*.cpp' ! -name context.cpp ! -name image_loader.cpp | sort | sed "s|^|$src/|")
for f in $sources "$here/torch_device.cpp"; do
  o=$work/obj/$(echo "${f#"$src/"}" | tr / _).o
  newer "$f" "$o" || continue
  throttle
  ( clang++ "${host[@]}" -c "$f" -o "$o" > "$o.log" 2>&1 || { echo "FAIL $f does not build"; tail -n 20 "$o.log"; rm -f "$o"; } ) &
done
wait
for f in $sources "$here/torch_device.cpp"; do [ -e "$work/obj/$(echo "${f#"$src/"}" | tr / _).o" ] || exit 1; done

# Two images: nfcxx's objects have its C++ runtime and the host's have libc++abi, and the type information of the two must
# not meet in one. The system's C++ library is named first, so a name that both have is the system's.
rt=(-L"$root/build" -lnfcxx_cudart_mtl -Wl,-rpath,"$root/build")
"$root/nfcxx" -std=c++17 -shared -fPIC "$work"/cu/*.o -o "$work/pkg/libinstantgs_kernels.dylib" "${rt[@]}" \
  -Wl,-install_name,@rpath/libinstantgs_kernels.dylib -Wl,-undefined,dynamic_lookup > "$work/link.log" 2>&1 &&
  clang++ -shared "$work"/obj/*.o -o "$work/pkg/_instantgs.so" -lc++ -lc++abi -L"$work/pkg" -linstantgs_kernels -Wl,-rpath,"$work/pkg" "${rt[@]}" \
    -L"$torch/lib" -ltorch -ltorch_cpu -lc10 -ltorch_python -Wl,-rpath,"$torch/lib" -Wl,-undefined,dynamic_lookup >> "$work/link.log" 2>&1 &&
  clang++ -std=c++17 -O2 -fPIC -w -shared -I"$pyinc" -I"$torch/include" -I"$jpeg/include" -I"$deflate/include" "$src/instantgs/interface/image_loader.cpp" \
    -o "$work/pkg/instantgs_image_loader.so" -L"$jpeg/lib" -ljpeg -L"$deflate/lib" -ldeflate -Wl,-undefined,dynamic_lookup >> "$work/link.log" 2>&1 ||
  { echo "FAIL the link"; tail -n 20 "$work/link.log"; exit 1; }
echo "ok   InstantGS builds for Metal"

scene=${INSTANTGS_SCENE:-}
if [ -z "$scene" ]; then
  scene=$work/scene
  [ -d "$scene/sparse" ] || "$py" "$here/synthetic_scene.py" "$scene" > "$work/scene.log" 2>&1 || { echo "FAIL synthetic_scene.py"; tail "$work/scene.log"; exit 1; }
fi
run() { (cd "$src" && PYTHONPATH="$work/pkg:$src:$here" INSTANTGS_NO_LPIPS=1 "$py" "$@"); }
rm -rf "$work/model"
# (to files: the workers that decode images keep a pipe open)
run train.py -s "$scene" -m "$work/model" --eval ${INSTANTGS_ARGS:-} > "$work/train.log" 2>&1
s=$?
if [ $s != 0 ]; then
  echo "FAIL train.py: status $s"; tail -n 20 "$work/train.log"; exit 1
fi
run render.py -m "$work/model" > "$work/render.log" 2>&1 || { echo "FAIL render.py"; tail -n 20 "$work/render.log"; exit 1; }
tr '\r' '\n' < "$work/train.log" | grep -a -E 'Training time' | sed 's/ *\[.*//'
grep -a -E 'SSIM|PSNR' "$work/render.log" | sed 's/ *\[.*//'
psnr=$(grep -a 'PSNR' "$work/render.log" | awk '{ print $3; exit }')
if awk -v p="$psnr" -v least="${INSTANTGS_PSNR:-30}" 'BEGIN { exit !(p >= least) }'; then echo "ok   InstantGS trains and renders on Metal"; else echo "FAIL the PSNR is below ${INSTANTGS_PSNR:-30}"; exit 1; fi
