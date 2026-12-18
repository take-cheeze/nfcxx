#!/usr/bin/env bash
# beambc lowering, end to end (docs/notes/beam-pathb.md, "M2"): the BEAM functions of tests/beambc/lower/lw.erl are lowered to C,
# compiled into a patched erts, attached to the loaded module, and called; every result and error must equal the interpreter's.
#
#   BEAMBC_OTP=dir   an OTP-29.2 source tree built with --disable-jit (and installed to $BEAMBC_OTP/../inst, or BEAMBC_INST), with
#                    tools/beambc/runtime/otp-29.2.patch applied and the runtime sources copied in: scripts/beambc-erts.sh does it
#   CC=...           the compiler for the generated C and for erts (default: nfcc of this repository; gcc makes the lowered code
#                    about a quarter faster, docs/notes/beam-pathb.md "Profile, and gcc for the generated C")
#   BEAMBC_BIG=1     instead of lw and lists: lower the whole compiler and stdlib applications (157 modules, 50 MB of C, about 25
#                    minutes to build) and compile OTP's own stdlib, kernel and compiler sources with them, interpreted and lowered
#                    (compile_check.erl); the .beam files must be equal. BEAMBC_SRC=dir names the OTP source tree (default: $BEAMBC_OTP)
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

if [ "${BEAMBC_BIG:-}" = 1 ]; then
  lib=$(echo "$inst"/lib/erlang/lib)
  cp tests/beambc/lower/compile_check.erl tests/beambc/lower/process_check.erl "$tmp/" && (cd "$tmp" && erlc compile_check.erl process_check.erl) || exit 1
  ruby tools/beambc/beambc.rb --lower-split "$otp/erts/emulator/beam" 8 "$lib"/compiler-*/ebin/*.beam "$lib"/stdlib-*/ebin/*.beam 2> "$tmp/lower.log"
  cp tools/beambc/runtime/beambc_rt.c tools/beambc/runtime/beambc_rt.h "$otp/erts/emulator/beam/"
  ( cd "$otp" && ERL_TOP=$PWD make -j"$(nproc)" emulator CC="$cc" EMU_CC="$cc" > "$tmp/build.log" 2>&1 ) || { echo "FAIL: erts build"; tail -5 "$tmp/build.log"; exit 1; }
  cp "$otp/bin/"*/beam.smp "$(echo "$inst"/lib/erlang/erts-*)/bin/beam.smp"
  (cd "$tmp" && erl -noshell -pa . -eval "compile_check:main([\"${BEAMBC_SRC:-$otp}\"])."); rc=$?
  [ $rc = 0 ] && echo "ok   the lowered compiler's output equals the interpreter's" || echo "FAIL (status $rc)"
  (cd "$tmp" && erl -noshell -pa . -eval 'process_check:main(["20000"]).') || rc=1
  exit $rc
fi

cp tests/beambc/lower/lw.erl tests/beambc/lower/check.erl tests/beambc/lower/lists_check.erl tests/beambc/lower/process_check.erl "$tmp/" && (cd "$tmp" && erlc lw.erl check.erl lists_check.erl process_check.erl) || exit 1
lists_beam=$(echo "$inst"/lib/erlang/lib/stdlib-*/ebin/lists.beam)
ruby tools/beambc/beambc.rb --lower-split "$otp/erts/emulator/beam" 8 "$tmp/lw.beam" "$lists_beam" 2> "$tmp/lower.log"
cp tools/beambc/runtime/beambc_rt.c tools/beambc/runtime/beambc_rt.h "$otp/erts/emulator/beam/"
( cd "$otp" && ERL_TOP=$PWD make -j"$(nproc)" emulator CC="$cc" EMU_CC="$cc" > "$tmp/build.log" 2>&1 ) || { echo "FAIL: erts build"; tail -5 "$tmp/build.log"; exit 1; }
erts=$(echo "$inst"/lib/erlang/erts-*)
cp "$otp/bin/"*/beam.smp "$erts/bin/beam.smp"
fail=0
for m in check lists_check "process_check:main([\"3000\"])"; do
  case $m in *:main*) call=$m ;; *) call="$m:main()" ;; esac
  out=$(cd "$tmp" && erl -noshell -pa . -eval "$call." 2>&1); rc=$?
  echo "$out"
  if [ $rc = 0 ]; then echo "ok   $m: lowered code equals the interpreter"; else echo "FAIL $m (status $rc)"; fail=1; fi
done
exit $fail
