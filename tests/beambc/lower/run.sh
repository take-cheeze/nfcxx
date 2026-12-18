#!/usr/bin/env bash
# beambc lowering, end to end (docs/notes/beam-pathb.md, "M2"): the BEAM functions of tests/beambc/lower/lw.erl are lowered to C,
# compiled into a patched erts, attached to the loaded module, and called; every result and error must equal the interpreter's.
#
#   BEAMBC_OTP=dir   an OTP-29.2 source tree built with --disable-jit (and installed to $BEAMBC_OTP/../inst, or BEAMBC_INST), with
#                    tools/beambc/runtime/otp-29.2.patch applied and the runtime sources copied in: scripts/beambc-erts.sh does it
#   CC=...           the compiler for the generated C and for erts (default: nfcc of this repository)
# Skips (exit 77) without a prepared tree.
set -u
cd "$(dirname "$0")/../../.."
root=$PWD
otp=${BEAMBC_OTP:-$root/build/beambc/otp}
inst=${BEAMBC_INST:-$(dirname "$otp")/inst}
cc=${CC:-$root/nfcc}
[ -d "$otp/erts/emulator/beam" ] && [ -x "$inst/bin/erl" ] || { echo "SKIP: no prepared OTP tree (BEAMBC_OTP=$otp; scripts/beambc-erts.sh)"; exit 77; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export PATH=$inst/bin:$PATH

cp tests/beambc/lower/lw.erl tests/beambc/lower/check.erl tests/beambc/lower/lists_check.erl "$tmp/" && (cd "$tmp" && erlc lw.erl check.erl lists_check.erl) || exit 1
lists_beam=$(echo "$inst"/lib/erlang/lib/stdlib-*/ebin/lists.beam)
ruby tools/beambc/beambc.rb --lower "$tmp/beambc_modules.c" "$tmp/lw.beam" "$lists_beam" 2> "$tmp/lower.log"
cp "$tmp/beambc_modules.c" tools/beambc/runtime/beambc_rt.c tools/beambc/runtime/beambc_rt.h "$otp/erts/emulator/beam/"
( cd "$otp" && ERL_TOP=$PWD make -j"$(nproc)" emulator CC="$cc" EMU_CC="$cc" > "$tmp/build.log" 2>&1 ) || { echo "FAIL: erts build"; tail -5 "$tmp/build.log"; exit 1; }
erts=$(echo "$inst"/lib/erlang/erts-*)
cp "$otp/bin/"*/beam.smp "$erts/bin/beam.smp"
fail=0
for m in check lists_check; do
  out=$(cd "$tmp" && erl -noshell -pa . -eval "$m:main()." 2>&1); rc=$?
  echo "$out"
  if [ $rc = 0 ]; then echo "ok   $m: lowered code equals the interpreter"; else echo "FAIL $m (status $rc)"; fail=1; fi
done
exit $fail
