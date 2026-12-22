#!/usr/bin/env bash
# Builds and runs the machine probe test (lib/prof/nfcxx_machine.c): the probe fills the struct, the text description
# is produced, and the sanity checks in tests/prof/machine.c pass.
set -eu
cd "$(dirname "$0")/../.."
out=build/prof
mkdir -p "$out"
# the runtime is built at the program's optimization level, so the probe is checked at -O0 too
for opt in -O0 -O2; do
  ${CC:-gcc} -std=c11 $opt -Wall -Wextra -Werror -pthread -Ilib/prof \
    lib/prof/nfcxx_machine.c tests/prof/machine.c -o "$out/machine" -lm
  "$out/machine"
done
# a 32-bit x86 build has loops of its own; it needs the 32-bit C library (g++-multilib)
if [ "$(uname -m)" = x86_64 ]; then
  if printf '#include <stdio.h>\nint main(void) { return 0; }\n' | ${CC:-gcc} -m32 -x c - -o "$out/m32" 2>/dev/null; then
    for opt in "-O0 -fPIC" -O2; do
      # shellcheck disable=SC2086  # two options
      ${CC:-gcc} -m32 -std=c11 $opt -Wall -Wextra -Werror -pthread -Ilib/prof \
        lib/prof/nfcxx_machine.c tests/prof/machine.c -o "$out/machine32" -lm
      "$out/machine32"
    done
  elif [ "${NFCXX_REQUIRE_M32:-0}" = 1 ]; then
    echo "FAIL: ${CC:-gcc} -m32 does not link (g++-multilib)"; exit 1
  else
    echo "SKIP: ${CC:-gcc} -m32 does not link; the 32-bit probe is not checked"
  fi
fi
