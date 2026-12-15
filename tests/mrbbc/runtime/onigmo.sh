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
# MRBBC_ONIGMO_NO_UNICODE_PROPERTIES=1 builds without Onigmo's Unicode property and age tables (USE_UNICODE_PROPERTIES and
# USE_UNICODE_AGE_PROPERTIES off in regenc.h): \p{...} beyond the POSIX classes is not recognized, and the library is
# about 350 KiB smaller, which a 512 KiB flash needs (MRBBC_TARGET=cortex-m4); give it a DIR of its own too.
set -eu
root=$(cd "$(dirname "$0")/../../.." && pwd)
dir=${1:-${MRBBC_ONIGMO_DIR:-$root/build/mrbbc-onigmo}}
tar_gz=${MRBBC_ONIGMO_TAR:-$root/3rd/mruby-onig-regexp/onigmo-6.2.0.tar.gz}  # MRBBC_ONIGMO_TAR: another copy of the tarball
tree=$dir/onigmo-6.2.0
if [ ! -f "$tree/.libs/libonigmo.a" ]; then
  rm -rf "$tree"
  mkdir -p "$dir"
  gzip -dc "$tar_gz" | tar -xf - -C "$dir"
  # st_foreach calls its callback with four arguments (st.c's st_general_foreach); regparse.c's take three, a signature
  # mismatch that traps on wasm (a named group's regexp, at its compile or free). They take the fourth.
  sed -i -E 's/^(i_(print_name_entry|free_name_entry|names|renumber_name)\(UChar\* key( ARG_UNUSED)?, NameEntry\* e, [A-Za-z]+\* (arg|map)( ARG_UNUSED)?)\)$/\1, int error_p ARG_UNUSED)/' \
    "$tree/regparse.c"
  [ "$(grep -c '^i_[a-z_]*(.*int error_p ARG_UNUSED)$' "$tree/regparse.c")" = 4 ] || { echo "onigmo: regparse.c's st_foreach callbacks did not patch" >&2; exit 1; }
  if [ "${MRBBC_ONIGMO_NO_UNICODE_PROPERTIES:-0}" = 1 ]; then
    sed -i -e 's|^#define USE_UNICODE_PROPERTIES$|/* #undef USE_UNICODE_PROPERTIES */|' \
      -e 's|^#define USE_UNICODE_AGE_PROPERTIES$|/* #undef USE_UNICODE_AGE_PROPERTIES */|' "$tree/regenc.h"
  fi
  # GCC 14+ makes -Wincompatible-pointer-types an error by default; Onigmo 6.2.0's st_foreach callbacks predate the
  # signature fix. Append the downgrade to the caller's/target's CFLAGS, or configure's -g -O2 default when unset.
  export CFLAGS="${CFLAGS:--g -O2} -Wno-error=incompatible-pointer-types"
  if ! (cd "$tree" && ./configure ${MRBBC_ONIGMO_HOST:+--host=$MRBBC_ONIGMO_HOST} --disable-shared --enable-static > "$dir/configure.log" 2>&1 &&
        make -j"$(nproc 2>/dev/null || echo 2)" libonigmo.la > "$dir/make.log" 2>&1); then
    echo "onigmo: the build failed, see $dir/make.log" >&2
    exit 1
  fi
fi
echo "$tree"
echo "$tree/.libs/libonigmo.a"
