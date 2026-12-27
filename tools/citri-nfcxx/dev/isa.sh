#!/usr/bin/env bash
# The machine code of the kernels on an AMD GPU that need not be there: Mesa's RADV compiles for the one that RADV_FORCE_FAMILY names.
# Watch for scratch memory and for many selects: an array with an index that is not a constant (docs/notes/cuda-vulkan.md).
# usage: dev/isa.sh [FAMILY [OUT_DIR]]   (default gfx1151, the Radeon 8060S; OUT_DIR keeps the shaders and the code)
set -euo pipefail
family=${1:-gfx1151}
here=$(cd "$(dirname "$0")" && pwd); root=$(cd "$here/../../.." && pwd)
if [ -n "${2:-}" ]; then mkdir -p "$2"; out=$(cd "$2" && pwd); else out=$(mktemp -d); trap 'rm -rf "$out"' EXIT; fi
glslc=$(command -v "${NFCXX_GLSLC:-glslc}")
icd=${RADV_ICD:-$(ls /usr/share/vulkan/icd.d/radeon_icd*.json | head -n 1)}
"${CXX:-g++}" -std=c++17 -O1 "$here/pipeline.cpp" -o "$out/pipeline" -lvulkan
cat > "$out/glslc" <<EOF
#!/usr/bin/env bash
for a in "\$@"; do case \$a in *.comp) cp "\$a" "$out/";; esac; done
exec "$glslc" "\$@"
EOF
chmod +x "$out/glslc"
(cd "$root" && NFCXX_CU_CACHE=$out/cache NFCXX_GLSLC=$out/glslc NFCXX_CUDA_TARGET=vulkan ./nfcxx -std=c++17 -O2 -fPIC -Ilib/vulkan -Ilib/cuda/host \
  -c tools/citri-nfcxx/src/engine.cu -o "$out/engine.o") > "$out/log" 2>&1 || { tail -n 20 "$out/log"; exit 1; }
for shader in "$out"/k*.comp; do
  name=$(grep -o 'f__*[A-Za-z0-9_]*()' "$shader" | tail -n 1 | sed 's/^f__*//;s/()$//')
  case $name in *attend*) threads=128 words=132;; *matmul_[48]_4*) threads=64 words=4352;; *matmul*) threads=64 words=1088;; *) threads=64 words=64;; esac
  "$glslc" --target-env=vulkan1.3 -O0 "$shader" -o "$out/$name.spv"
  VK_DRIVER_FILES=$icd RADV_FORCE_FAMILY=$family RADV_DEBUG=shaders,nocache "$out/pipeline" "$out/$name.spv" "$threads" "$words" > "$out/$name.txt" 2>&1 || { tail -n 3 "$out/$name.txt"; exit 1; }
  python3 "$here/isa.py" "$name" < "$out/$name.txt"
done
