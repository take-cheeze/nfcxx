#!/bin/sh
# Usage: lean/ProvedCode/test.sh -- assemble asm/*.s with the system assembler and run them on a few inputs.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp "${TMPDIR:-/tmp}/provedcode-test-XXXXXX")
trap 'rm -f "$out"' EXIT
${CC:-cc} -o "$out" "$here/harness.c" "$here"/asm/*.s
"$out"
