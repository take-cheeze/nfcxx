#!/usr/bin/env bash
# Compiles the nfcast-py engine (no link, no run) for the 32-bit cross targets, with exceptions and RTTI off and
# warnings as errors: the PSP (psp-g++, from $PSPDEV/bin or PATH) and the Wio Terminal (arm-none-eabi-g++, Cortex-M4).
# A target whose compiler is missing is skipped, unless NFCAST_PY_CROSS_REQUIRE names it ("wio", "psp wio").
cd "$(dirname "$0")/../.."
flags=(-std=c++17 -O2 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-unused-parameter -Werror -I lib/ast/py)
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
check() {  # NAME COMPILER [TARGET FLAGS...]
  local name=$1 cc=$2; shift 2
  if ! command -v "$cc" > /dev/null; then
    if [[ " ${NFCAST_PY_CROSS_REQUIRE:-} " == *" $name "* ]]; then echo "FAIL nfcast-py $name: $cc not found"; fail=1; else echo "skip nfcast-py $name: $cc not found"; fi
    return
  fi
  local f bad=0
  for f in lib/ast/py/*.cpp; do
    "$cc" "${flags[@]}" "$@" -c "$f" -o "$tmp/$(basename "$f" .cpp).o" > "$tmp/log" 2>&1 || { bad=1; head -20 "$tmp/log"; }
  done
  if [ $bad = 0 ]; then echo "ok   nfcast-py $name: the engine compiles ($("$cc" --version | head -1))"; else echo "FAIL nfcast-py $name"; fail=1; fi
}
psp=psp-g++; [ -n "${PSPDEV:-}" ] && [ -x "$PSPDEV/bin/psp-g++" ] && psp=$PSPDEV/bin/psp-g++
check psp "$psp"
check wio "${ARM_CXX:-arm-none-eabi-g++}" -mcpu=cortex-m4 -mthumb
exit $fail
