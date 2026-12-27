#!/bin/sh
# Renders shampoo's shaders offscreen. shampoo states no licence, so none of it is in this repository: pass a checkout.
#   git clone https://github.com/wx257osn2/shampoo /tmp/shampoo
#   tests/amp/shampoo/run.sh /tmp/shampoo /tmp/out [sycl-build.rb options, e.g. --backend=vulkan --cxx=$PWD/nfcxx]
# Writes <out>/<shader>.ppm. Not run by CI.
set -eu
dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$dir/../../.." && pwd)
src=$(cd "$1" && pwd)/src
mkdir -p "$2"
out=$(cd "$2" && pwd)
shift 2
[ $# -gt 0 ] || set -- --cpu "--cxx=$root/nfcxx"
render() {
  shader=$1
  shift
  name=$(basename "$shader" .hpp)
  # The shaders declare MSVC's __declspec(property) member `side`, so its uses become the getter.
  sed -e '/__declspec(property/d' -e 's/cam\.side/cam.get_side()/g' "$shader" >"$out/$name.hpp"
  printf '#define SHADER_HPP "%s"\n#include "%s"\n' "$out/$name.hpp" "$dir/render.cpp" >"$out/$name.cpp"
  if "$root/scripts/sycl-build.rb" --amp "$@" -I"$dir" "$out/$name.cpp" -o "$out/$name" >"$out/$name.log" 2>&1 &&
     "$out/$name" "$out/$name.ppm"; then
    echo "ok $name"
  else
    echo "FAIL $name (see $out/$name.log)"
    return 1
  fi
}

# the builds are independent: run them side by side
pids=
for shader in "$src/shader.hpp" "$src"/sample/*.hpp; do
  render "$shader" "$@" &
  pids="$pids $!"
done
fail=0
for pid in $pids; do
  wait "$pid" || fail=1
done
exit $fail
