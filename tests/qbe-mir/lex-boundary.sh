#!/usr/bin/env bash
# QBE's lexer reads its input 64 KiB at a time (3rd/qbe parse.c, branch qbemir-parse-speed). A name starting with s
# or d is first tried as a float constant (s_1.5, d_1.5); when that letter is the last byte of a buffer, the try reads
# the next buffer and the name's fast path must not take its first letter from the buffer. Each file here puts a
# keyword's first letter there (storew in a function, data at the top level); both build/qbe and qbemir must accept it
# (qbemir has a reader of its own since, il-parse.c, which has no buffer to end: here for the same words).
#   tests/qbe-mir/lex-boundary.sh          build first: scripts/setup-qbe.sh, scripts/setup-qbe-mir.sh
# QBEMIR_ARCH (tests/qbe-mir/arch.sh): another target's qbemir-run under qemu (build/qbe is the host's either way).
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
python3 - "$tmp" <<'PY'
import sys
d = sys.argv[1]
def make(prefix, kwline, suffix):
    s = prefix + '#' + ' ' * (65535 - 1 - len(prefix) - 2) + '\n' + '\t'
    assert len(s) == 65535
    return s + kwline + suffix
open(d + '/s.ssa', 'w').write(make('export function w $main() {\n@start\n\t%p =l alloc4 4\n', 'storew 42, %p\n',
                                   '\t%r =w loadw %p\n\tret %r\n}\n'))
open(d + '/d.ssa', 'w').write(make('', 'data $x = { w 42 }\n',
                                   'export function w $main() {\n@start\n\t%r =w loadw $x\n\tret %r\n}\n'))
PY
fail=0
for k in s d; do
  if "$root/build/qbe/qbe" "$tmp/$k.ssa" >/dev/null 2>"$tmp/err"; then echo "ok   qbe $k"; else echo "FAIL qbe $k: $(head -1 "$tmp/err")"; fail=1; fi
  ${qmexec[@]+"${qmexec[@]}"} "$qmdir/qbemir-run" "$tmp/$k.ssa" 2>"$tmp/err"; rc=$?
  if [ $rc = 42 ]; then echo "ok   qbemir $k"; else echo "FAIL qbemir $k: status $rc $(head -1 "$tmp/err")"; fail=1; fi
done
exit $fail
