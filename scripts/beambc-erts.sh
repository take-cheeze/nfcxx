#!/usr/bin/env bash
# Builds the erts that tests/beambc/lower/run.sh needs: OTP-29.2 (the interpreter build, no JIT) with the beambc runtime patch
# (tools/beambc/runtime/otp-29.2.patch) and glue (beambc_rt.c, beambc_rt.h), into build/beambc/otp and build/beambc/inst.
# About ten minutes on four cores; needs git, make, perl, autoconf and a C compiler. BEAMBC_CC=cc|nfcc picks the compiler for erts
# (default: the host's; nfcc builds it too, docs/notes/beam-pathb.md "erts built with nfcc").
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
b=$root/build/beambc
mkdir -p "$b"
[ -d "$b/otp" ] || git clone -q --depth 1 --branch OTP-29.2 https://github.com/erlang/otp "$b/otp"
cd "$b/otp"
if ! grep -q beambc erts/emulator/beam/bif.tab; then patch -s -p1 < "$root/tools/beambc/runtime/otp-29.2.patch"; fi
cp "$root/tools/beambc/runtime/beambc_rt.c" "$root/tools/beambc/runtime/beambc_rt.h" erts/emulator/beam/
[ -f erts/emulator/beam/beambc_modules.c ] || printf '#include "beambc_rt.h"\nBcModule *const bc_modules[] = {0};\n' > erts/emulator/beam/beambc_modules.c
for k in 0 1 2 3 4 5 6 7; do   # the chunks beambc.rb --lower-split fills in
  [ -f erts/emulator/beam/beambc_m$k.c ] || printf '#include "beambc_rt.h"\n' > erts/emulator/beam/beambc_m$k.c
done
[ -x configure ] || ./otp_build autoconf >/dev/null
[ -f Makefile ] || ./configure --disable-jit --without-ssl --without-termcap --without-javac --without-odbc --without-wx --prefix="$b/inst" >/dev/null
export ERL_TOP=$PWD
cc=${BEAMBC_CC:-}
# the whole of OTP stops in the debugger application (warnings as errors on wx_object): -k, then install what exists
make -k -j"$(nproc)" ${cc:+CC="$cc" EMU_CC="$cc"} >/dev/null 2>&1 || true
make -k install >/dev/null 2>&1 || true
[ -x "$b/inst/bin/erl" ] && echo "built: $b/inst/bin/erl" || { echo "build failed"; exit 1; }
