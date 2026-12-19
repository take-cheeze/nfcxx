#!/usr/bin/env bash
# beambc's reader (tools/beambc/beam_file.rb) on every .beam file of OTP's kernel, stdlib and compiler applications:
#  1. each decodes and encodes again to the same Code chunk;
#  2. each function's instruction and label counts equal beam_disasm's (OTP's own disassembler, tests/beambc/oracle.erl).
# Needs erl and erlc (OTP-29); without them it skips (exit 77). OTP_LIB=dir to name the lib directory (default: from erl).
set -u
cd "$(dirname "$0")/../.."
root=$PWD
command -v erl >/dev/null && command -v erlc >/dev/null || { echo "SKIP: no erl/erlc"; exit 77; }
command -v ruby >/dev/null || { echo "SKIP: no ruby"; exit 77; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
lib=${OTP_LIB:-$(erl -noshell -eval 'io:format("~ts", [code:lib_dir()]), halt().')}
files=$(ls "$lib"/kernel-*/ebin/*.beam "$lib"/stdlib-*/ebin/*.beam "$lib"/compiler-*/ebin/*.beam 2>/dev/null)
[ -n "$files" ] || { echo "SKIP: no beam files under $lib"; exit 77; }
n=$(echo "$files" | wc -l)
fail=0

if ruby tools/beambc/beambc.rb --roundtrip $files > "$tmp/rt.txt" 2>&1; then
  echo "ok   round trip: $(tail -1 "$tmp/rt.txt")"
else
  echo "FAIL round trip:"; head -5 "$tmp/rt.txt"; fail=1
fi

erlc -o "$tmp" tests/beambc/oracle.erl || exit 1
erl -noshell -pa "$tmp" -s oracle main $files > "$tmp/oracle.txt" 2>&1
for f in $files; do echo "== $(basename "$f")"; ruby tools/beambc/beambc.rb --summary "$f"; done > "$tmp/mine.txt" 2>&1
if cmp -s "$tmp/oracle.txt" "$tmp/mine.txt"; then
  echo "ok   functions, instruction and label counts equal beam_disasm's ($n files)"
else
  echo "FAIL counts differ from beam_disasm:"; diff "$tmp/oracle.txt" "$tmp/mine.txt" | head -10; fail=1
fi
exit $fail
