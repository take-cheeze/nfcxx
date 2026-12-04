#!/usr/bin/env bash
# The Onigmo 6.2.0 that mrbrt.c's Regexp links (the Ruby syntax). It is the vendored tarball, 3rd/mruby-onig-regexp/
# onigmo-6.2.0.tar.gz, unpacked and built as a static library in a build directory (not in the tree): the runtime then
# needs no shared library on the target. It prints two lines, the include directory and the archive libonigmo.a, and
# builds them on the first call (about ten seconds). The gem of the mruby tool builds the same tarball the same way.
#
#   tests/mrbbc/runtime/onigmo.sh [DIR]     DIR defaults to $MRBBC_ONIGMO_DIR, else build/mrbbc-onigmo under the repo root.
#
# A cross build (tests/mrbbc/runtime/fiber_arm.sh): MRBBC_ONIGMO_HOST is configure's --host (e.g. arm-linux-gnueabihf) and
# CFLAGS the target's flags; give it a DIR of its own.
set -eu
root=$(cd "$(dirname "$0")/../../.." && pwd)
dir=${1:-${MRBBC_ONIGMO_DIR:-$root/build/mrbbc-onigmo}}
tar_gz=$root/3rd/mruby-onig-regexp/onigmo-6.2.0.tar.gz
tree=$dir/onigmo-6.2.0
if [ ! -f "$tree/.libs/libonigmo.a" ]; then
  rm -rf "$tree"
  mkdir -p "$dir"
  gzip -dc "$tar_gz" | tar -xf - -C "$dir"
  if ! (cd "$tree" && ./configure ${MRBBC_ONIGMO_HOST:+--host=$MRBBC_ONIGMO_HOST} --disable-shared --enable-static > "$dir/configure.log" 2>&1 &&
        make libonigmo.la > "$dir/make.log" 2>&1); then
    echo "onigmo: the build failed, see $dir/make.log" >&2
    exit 1
  fi
fi
echo "$tree"
echo "$tree/.libs/libonigmo.a"
