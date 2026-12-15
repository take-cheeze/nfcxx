#!/usr/bin/env bash
# The Naraku regular expression engine that mrbrt.c's Regexp links (naraku_onigmo.h, the Ruby syntax).
# It is the vendored submodule 3rd/naraku, copied and built as a static library in a build directory (not in the tree):
# the runtime then needs no shared library on the target. It prints two lines, the include directory and the archive
# libnaraku.a, and builds them on the first call.
#
#   tests/mrbbc/runtime/naraku.sh [DIR]     DIR defaults to $MRBBC_NARAKU_DIR, else build/mrbbc-naraku under the repo root.
#
# A cross build (tests/mrbbc/runtime/fiber_arm.sh, scripts/setup-mrbbc-wasm.rb): MRBBC_NARAKU_HOST is the target triple
# (e.g. arm-linux-gnueabihf, arm-none-eabi, wasm32-unknown-emscripten) when CC/AR are not set, and CFLAGS are the
# target's flags; give it a DIR of its own.
set -eu
root=$(cd "$(dirname "$0")/../../.." && pwd)
dir=${1:-${MRBBC_NARAKU_DIR:-$root/build/mrbbc-naraku}}
src=${MRBBC_NARAKU_SRC:-$root/3rd/naraku}
tree=$dir/naraku
if [ ! -f "$tree/build/libnaraku.a" ] || [ ! -d "$tree/include/naraku" ]; then
  rm -rf "$tree"
  mkdir -p "$tree"
  tar -C "$src" --exclude=.git --exclude=build -cf - . | tar -C "$tree" -xf -
  cc_arg=${CC:-}
  ar_arg=${AR:-}
  if [ -z "$cc_arg" ] && [ -n "${MRBBC_NARAKU_HOST:-}" ]; then
    case "$MRBBC_NARAKU_HOST" in
      wasm32-unknown-emscripten) cc_arg=emcc; ar_arg=emar ;;
      *) cc_arg=${MRBBC_NARAKU_HOST}-gcc; ar_arg=${MRBBC_NARAKU_HOST}-ar ;;
    esac
  fi
  make_args=(-C "$tree" -j"$(nproc 2>/dev/null || echo 2)" build/libnaraku.a)
  [ -n "$cc_arg" ] && make_args+=("CC=$cc_arg")
  [ -n "$ar_arg" ] && make_args+=("AR=$ar_arg")
  export CFLAGS="${CFLAGS:-} -g0 -Wno-error"
  if ! make "${make_args[@]}" > "$dir/make.log" 2>&1; then
    echo "naraku: the build failed, see $dir/make.log" >&2
    tail -n 40 "$dir/make.log" >&2 || true
    exit 1
  fi
fi
echo "$tree/include"
echo "$tree/build/libnaraku.a"
